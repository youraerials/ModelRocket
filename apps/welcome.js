// Welcome / Models: choose a Gemma model, download it, and start it.
//
// Opens by itself at login while no model is installed, and from the launcher
// afterwards to switch or add models. All the work is done by the rocket-llm
// command; this app shows its progress.
Rocket.load("services.js");

const CATALOG_PATH = Rocket.system.env("ROCKET_MODELS") || "/usr/share/rocket/models.json";
const MODELS_DIR = HOME + "/.local/share/rocket/models";
const TERMS_PAGE = "huggingface.co/google";

const catalog = (function () {
  try { return JSON.parse(Rocket.fs.readFile(CATALOG_PATH) || "[]"); } catch (e) { return []; }
})();

// ----- this computer -----
// What the machine has, so the choice of model can be an informed one.

const ramGB = (function () {
  const m = /MemTotal:\s+(\d+)/.exec(Rocket.fs.readFile("/proc/meminfo") || "");
  return m ? Math.round(parseInt(m[1], 10) / 1048576) : 0;
})();

const cpu = (function () {
  const text = Rocket.fs.readFile("/proc/cpuinfo") || "";
  const name = /^model name\s*:\s*(.+)$/m.exec(text);
  const threads = (text.match(/^processor\s*:/gm) || []).length;
  // Physical cores: distinct (socket, core) pairs. Not every architecture lists them.
  const seen = {};
  let cores = 0;
  text.split("\n\n").forEach(function (block) {
    const pid = /^physical id\s*:\s*(\d+)/m.exec(block), cid = /^core id\s*:\s*(\d+)/m.exec(block);
    if (!pid || !cid) return;
    const key = pid[1] + ":" + cid[1];
    if (!seen[key]) { seen[key] = true; cores++; }
  });
  return {
    name: name ? name[1].replace(/\((R|TM)\)/g, "").replace(/\s+CPU\b/, "").replace(/\s+@.*$/, "").replace(/\s+/g, " ").trim() : "",
    cores: cores || threads || 1,
    threads: threads || 1,
  };
})();

// Graphics adapters, from the kernel's device list and the PCI id database
const gpus = (function () {
  const VENDORS = { "8086": "Intel", "1002": "AMD", "10de": "NVIDIA", "1af4": "Virtual", "1234": "Virtual", "15ad": "Virtual", "106b": "Apple" };
  const ids = Rocket.fs.readFile("/usr/share/hwdata/pci.ids") || "";
  const out = [], seen = {};
  Rocket.fs.listDir("/sys/class/drm").forEach(function (entry) {
    if (!/^card\d+$/.test(entry)) return;
    const uevent = Rocket.fs.readFile("/sys/class/drm/" + entry + "/device/uevent") || "";
    const id = /^PCI_ID=([0-9A-Fa-f]{4}):([0-9A-Fa-f]{4})/m.exec(uevent);
    const driver = /^DRIVER=(.+)$/m.exec(uevent);
    if (!id || seen[id[0]]) return;
    seen[id[0]] = true;
    const vendor = id[1].toLowerCase(), device = id[2].toLowerCase();
    let model = "";
    // pci.ids: a vendor line "8086  Intel Corporation", then its devices indented by one tab
    const at = ids.indexOf("\n" + vendor + "  ");
    if (at >= 0) {
      const next = ids.slice(at + 1).search(/\n[0-9a-f]{4}  /);
      const section = next >= 0 ? ids.slice(at, at + 1 + next) : ids.slice(at);
      const hit = new RegExp("\\n\\t" + device + "  (.+)").exec(section);
      if (hit) model = hit[1];
    }
    // "TigerLake-LP GT2 [Iris Xe Graphics]" reads better as "Iris Xe Graphics"
    const bracket = /\[([^\]]+)\]\s*$/.exec(model);
    const vname = VENDORS[vendor] || "";
    let label = bracket ? bracket[1] : model;
    if (vname === "Virtual") label = "Virtual display (no GPU)";
    else if (vname && label.indexOf(vname) < 0) label = (vname + " " + label).trim();
    out.push({ label: label || "Graphics adapter", virtual: vname === "Virtual", driver: driver ? driver[1] : "" });
  });
  return out;
})();

// ----- how fast would each model be here -----
// The model runs on the CPU. Speed falls roughly in proportion to the model's
// size, so one real measurement on this machine predicts the others. Until a
// model has been run, a cautious guess from the number of cores stands in.

const BENCH_PATH = HOME + "/.config/rocket/benchmark.json";
const bench = observable((function () {
  try { return JSON.parse(Rocket.fs.readFile(BENCH_PATH) || "null"); } catch (e) { return null; }
})());   // { file, sizeGB, tps }

function tokensPerSecond(m) {
  const b = bench.value;
  if (b && b.tps > 0 && b.sizeGB > 0) return { tps: b.tps * b.sizeGB / m.sizeGB, measured: b.file === m.file, fromMeasure: true };
  // Unmeasured: a laptop-class core does about 8 tokens/s per GB of model, and
  // memory speed stops more than 8 cores from helping much
  return { tps: 8 * Math.min(cpu.cores, 8) / m.sizeGB, measured: false, fromMeasure: false };
}

function paceWord(tps) {
  return tps >= 15 ? "fast" : tps >= 6 ? "comfortable" : tps >= 2.5 ? "slow" : "very slow";
}

function fits(m) { return !ramGB || m.minRamGB <= ramGB; }

// Time one short reply from the running model and remember the result
let measuring = false;
function measure() {
  const file = currentFile();
  const m = catalog.filter(function (c) { return c.file === file; })[0];
  if (!m || measuring || (bench.value && bench.value.file === file)) return;
  measuring = true;
  LLM.health().then(function (state) {
    if (state !== "ready") { measuring = false; setTimeout(measure, 3000); return; }
    const body = JSON.stringify({ messages: [{ role: "user", content: "Write three sentences about the sea." }], max_tokens: 80 });
    run(LLM.curl(["-m", "120", "-H", "Content-Type: application/json", "--data-binary", "@-", "http://llm/v1/chat/completions"]), { stdin: body }).then(function (r) {
      measuring = false;
      let tps = 0;
      try { tps = JSON.parse(r.out).timings.predicted_per_second; } catch (e) {}
      if (!(tps > 0)) return;
      const result = { file: file, sizeGB: m.sizeGB, tps: Math.round(tps * 10) / 10 };
      Rocket.fs.mkdir(HOME + "/.config/rocket");
      Rocket.fs.writeFile(BENCH_PATH, JSON.stringify(result));
      bench.value = result;
    });
  });
}

const online = observable("checking");   // checking | yes | no
const wifi = observable(null);           // null = not looked yet; [] = no Wi-Fi networks or no Wi-Fi device
const wifiPick = observable("");
const wifiPassword = observable("");
const wifiState = observable("");        // "", "connecting", or an error message
const picked = observable(suggested());
const job = observable(null);            // { id, stage, percent } while downloading
const failure = observable("");
const refresh = observable(0);           // bumped when files on disk changed

// The largest model that fits in memory and would still answer at a comfortable pace
function suggested() {
  let best = catalog.length ? catalog[0].id : "";
  catalog.forEach(function (m) { if (fits(m) && tokensPerSecond(m).tps >= 6) best = m.id; });
  return best;
}

// File name the "current" link points at; empty while no model is installed
const current = observable("");
function currentFile() { return current.value; }
function readCurrent() {
  run(["readlink", MODELS_DIR + "/current.gguf"]).then(function (r) {
    current.value = r.code === 0 ? r.out.trim() : "";
    if (current.value) measure();
  });
}
readCurrent();

function downloaded(m) { return Rocket.fs.exists(MODELS_DIR + "/" + m.file); }
function inUse(m) { return currentFile() === m.file; }

// ----- network -----

function checkNetwork() {
  run(["curl", "-sI", "-m", "6", "-o", "/dev/null", "-w", "%{http_code}", "https://huggingface.co"]).then(function (r) {
    const ok = r.code === 0 && r.out.charAt(0) !== "0" && r.out !== "";
    online.value = ok ? "yes" : "no";
    if (!ok) { scanWifi(); setTimeout(checkNetwork, 5000); }
  });
}
checkNetwork();

function scanWifi() {
  run(["nmcli", "-t", "-f", "IN-USE,SIGNAL,SECURITY,SSID", "device", "wifi", "list"]).then(function (r) {
    if (r.code !== 0) { wifi.value = []; return; }
    const seen = {}, list = [];
    r.out.split("\n").forEach(function (line) {
      // Fields are colon-separated; the SSID is last and may itself contain escaped colons
      const m = /^([* ]?):(\d*):([^:]*):(.*)$/.exec(line);
      if (!m || !m[4] || seen[m[4]]) return;
      seen[m[4]] = true;
      list.push({ ssid: m[4].replace(/\\:/g, ":"), signal: parseInt(m[2] || "0", 10), secure: m[3] !== "" && m[3] !== "--" });
    });
    list.sort(function (a, b) { return b.signal - a.signal; });
    wifi.value = list.slice(0, 8);
  });
}

function connectWifi() {
  const net = (wifi.value || []).filter(function (n) { return n.ssid === wifiPick.value; })[0];
  if (!net || wifiState.value === "connecting") return;
  const cmd = ["nmcli", "device", "wifi", "connect", net.ssid];
  if (net.secure) cmd.push("password", wifiPassword.value);
  wifiState.value = "connecting";
  run(cmd).then(function (r) {
    if (r.code === 0) {
      wifiState.value = "";
      wifiPassword.value = "";
      online.value = "checking";
      checkNetwork();
    } else {
      wifiState.value = (r.err || r.out).trim().split("\n").pop() || "Could not connect";
    }
  });
}

// ----- download -----

function install(id) {
  if (job.value) return;
  failure.value = "";
  job.value = { id: id, stage: "image", percent: -1 };
  let err = "";
  Rocket.proc.spawn(["rocket-llm", "pull", id], {
    onStdout: lineSplitter(function (line) {
      const m = /^stage (\S+)/.exec(line);
      if (m) job.update(function (j) { j.stage = m[1]; j.percent = -1; });
    }),
    onStderr: function (chunk) {
      // curl's progress bar: the last percentage in the chunk is the current one
      const all = chunk.match(/(\d+(?:\.\d+)?)%/g);
      if (all) {
        const p = parseFloat(all[all.length - 1]);
        if (!job.value || Math.floor(p) !== Math.floor(job.value.percent)) job.update(function (j) { j.percent = p; });
      } else {
        err += chunk;
      }
    },
    onExit: function (code) {
      job.value = null;
      if (code !== 0) failure.value = (err.trim().split("\n").pop() || "The download did not finish") + ". Press the button to try again; it continues where it stopped.";
      readCurrent();
      refresh.value++;
    },
  });
}

function useModel(id) {
  if (job.value) return;
  job.value = { id: id, stage: "start", percent: -1 };
  run(["rocket-llm", "use", id]).then(function (r) {
    job.value = null;
    if (r.code !== 0) failure.value = (r.err || "").trim();
    readCurrent();
  });
}

function removeModel(id) {
  run(["rocket-llm", "remove", id]).then(function () { readCurrent(); refresh.value++; });
}

// ----- UI -----

function modelRow(m) {
  const tooBig = !fits(m);
  const est = tokensPerSecond(m);
  const rate = est.tps >= 10 ? Math.round(est.tps) : Math.round(est.tps * 10) / 10;
  const speed = est.measured ? "Measured " + rate + " tokens/s on this computer"
    : (est.fromMeasure ? "About " : "Roughly ") + rate + " tokens/s here, " + paceWord(est.tps);
  const selected = picked.value === m.id;
  const have = downloaded(m), active = inUse(m);
  const state = active ? "In use" : have ? "Downloaded" : m.sizeGB + " GB download";
  return new Box(
    new HStack([
      new Canvas(function (x, y, w, h) {
        Rocket.display.drawCircle(x + 9, y + 9, 8, selected ? Theme.accent : Theme.dim, 1.5);
        if (selected) Rocket.display.fillCircle(x + 9, y + 9, 4.5, Theme.accent);
      }, { width: 18, height: 18 }),
      new VStack([
        new HStack([
          new Text(m.name, { style: "headline" }),
          m.id === suggested() ? new Box(new Text("Suggested", { size: 11, color: Theme.accent }), { padding: [1, 6], radius: 4, background: mixColor(Theme.accent, Theme.background, 0.85) }) : null,
        ], { spacing: 8 }),
        new Text(m.note + (tooBig ? ". Needs about " + m.minRamGB + " GB of memory; this machine has " + ramGB + "." : ""),
          { style: "caption", color: tooBig ? Theme.warn : Theme.secondary, wrap: true }),
        tooBig ? null : new Text(speed, { style: "caption", color: est.tps >= 6 ? Theme.good : est.tps >= 2.5 ? Theme.warn : Theme.bad }),
      ], { spacing: 2 }).flex(),
      new Text(state, { size: TypeScale.footnote, color: active ? Theme.good : Theme.secondary }),
    ], { spacing: 12, align: "center" }),
    {
      padding: [10, 12], radius: Theme.radius, stretch: true,
      background: selected ? Theme.raised : Theme.surface,
      hoverBackground: Theme.hover,
      onTap: function () { if (!job.value) picked.value = m.id; },
    });
}

function progressPanel(j) {
  const m = catalog.filter(function (c) { return c.id === j.id; })[0] || { name: j.id, sizeGB: 0 };
  const text = {
    image: "Fetching the model runner (about 0.9 GB)",
    model: "Downloading " + m.name + (j.percent >= 0 ? "  " + j.percent.toFixed(0) + "%" : ""),
    start: "Starting " + m.name,
    done: "Finishing",
  }[j.stage] || "Working";
  return new VStack([
    new Text(text, { color: Theme.text }),
    new ProgressBar(function () { return j.stage === "model" && j.percent >= 0 ? j.percent / 100 : j.stage === "start" || j.stage === "done" ? 1 : 0.03; }),
    new Text("You can keep using the computer. Closing this window stops the download; it resumes next time.", { style: "caption", color: Theme.secondary, wrap: true }),
  ], { spacing: 8, align: "stretch" });
}

function offlinePanel() {
  const list = wifi.value;
  const rows = [
    new Text("No internet connection", { style: "title" }),
    new Text("A model is a download of a few gigabytes. Plug in a network cable, or choose a Wi-Fi network.", { color: Theme.secondary, wrap: true }),
  ];
  if (list && list.length) {
    list.forEach(function (n) {
      const on = wifiPick.value === n.ssid;
      rows.push(new Box(
        new HStack([
          new Text(n.ssid, { color: Theme.text }),
          new Spacer(),
          new Text((n.secure ? "Secured   " : "Open   ") + n.signal + "%", { size: TypeScale.footnote, color: Theme.secondary }),
        ]),
        { padding: [8, 12], radius: Theme.radius, stretch: true, background: on ? Theme.raised : Theme.surface, hoverBackground: Theme.hover,
          onTap: function () { wifiPick.value = n.ssid; wifiState.value = ""; } }));
    });
    const net = list.filter(function (n) { return n.ssid === wifiPick.value; })[0];
    if (net) {
      rows.push(new HStack([
        net.secure ? new TextField(wifiPassword, { placeholder: "Password for " + net.ssid, secure: true, autofocus: true, onSubmit: connectWifi, id: "wifi-password" }).flex() : new Spacer(),
        new Button(wifiState.value === "connecting" ? "Connecting" : "Connect", connectWifi, { style: "filled", disabled: wifiState.value === "connecting" }),
      ], { spacing: 8 }));
      if (wifiState.value && wifiState.value !== "connecting") rows.push(new Text(wifiState.value, { style: "caption", color: Theme.bad, wrap: true }));
    }
  } else if (list) {
    rows.push(new Text("No Wi-Fi networks found. Waiting for a connection...", { style: "caption", color: Theme.dim }));
  }
  return new VStack(rows, { spacing: 8, align: "stretch" });
}

function specLine(label, value) {
  return new HStack([
    new Text(label, { size: TypeScale.footnote, color: Theme.secondary }).frame(76),
    new Text(value, { size: TypeScale.footnote, color: Theme.text, truncate: true }).flex(),
  ], { spacing: 8, align: "top" });
}

function computerCard() {
  const real = gpus.filter(function (g) { return !g.virtual; });
  const graphics = real.length ? real.map(function (g) { return g.label; }).join(", ") : gpus.length ? gpus[0].label : "None found";
  const b = bench.value;
  return new Box(
    new VStack([
      new Text("This computer", { style: "caption", color: Theme.secondary }),
      specLine("Processor", (cpu.name || "CPU") + "  (" + cpu.cores + (cpu.cores === 1 ? " core" : " cores") + (cpu.threads > cpu.cores ? ", " + cpu.threads + " threads" : "") + ")"),
      specLine("Memory", ramGB ? ramGB + " GB" : "Unknown"),
      specLine("Graphics", graphics),
      new Text(b
        ? "Speeds below are worked out from a test of the installed model on this computer. The model runs on the processor; graphics hardware is not used yet."
        : "Speeds below are rough guesses from the processor until a model has been run here. The model runs on the processor; graphics hardware is not used yet.",
        { style: "caption", color: Theme.dim, wrap: true }),
    ], { spacing: 4, align: "stretch" }),
    { padding: [10, 12], radius: Theme.radius, background: Theme.surface, border: Theme.border, stretch: true });
}

function buildUI() {
  refresh.value;   // rebuild when files changed
  const first = !currentFile();
  const m = catalog.filter(function (c) { return c.id === picked.value; })[0];
  const j = job.value;

  let action = null;
  if (j) action = progressPanel(j);
  else if (m) {
    const buttons = [new Spacer()];
    if (downloaded(m) && !inUse(m)) buttons.push(new Button("Remove", function () { removeModel(m.id); }, { style: "plain", color: Theme.bad }));
    if (inUse(m)) buttons.push(new Button("Open Assistant", function () { launch(["rocket", "run", "assistant"]); Rocket.window.close(); }, { style: "filled" }));
    else if (downloaded(m)) buttons.push(new Button("Use " + m.name, function () { useModel(m.id); }, { style: "filled" }));
    else buttons.push(new Button("Download " + m.name, function () { install(m.id); }, { style: "filled", disabled: online.value !== "yes" }));
    action = new HStack(buttons, { spacing: 8 });
  }

  const header = [
    new Text(first ? "Welcome to ModelRocket" : "Models", { style: "largeTitle" }),
    new Text(first
      ? "One step is left: choosing the model that runs on this computer. It stays on this machine, in a container with no network access."
      : "The model that runs on this computer. Switching takes a few seconds.", { color: Theme.secondary, wrap: true }),
  ];

  const body = online.value === "no" && !j
    ? [offlinePanel(), new Divider()]
    : [computerCard()];

  return new VStack(header.concat(body, [
    new ScrollView(catalog.map(modelRow), { spacing: 6, padding: [0, 10, 0, 0], stateId: "models" }),
    failure.value ? new Text(failure.value, { style: "caption", color: Theme.bad, wrap: true }) : null,
    action,
    new Text("Gemma is made by Google and is downloaded from Hugging Face under its own licence, shown on its page at " + TERMS_PAGE + ".", { style: "caption", color: Theme.dim, wrap: true }),
  ]), { padding: 20, spacing: 12, align: "stretch" });
}

new UIApp(buildUI, { window: { title: "Models", appId: "rocket.welcome", width: 660, height: 720 } });
