// Assistant: a chat with the local Gemma model.
// The model runs in an isolated container (see rocket-llm); this app only
// talks to its socket.
Rocket.load("services.js");

const messages = observable([]);       // [{ role: "user" | "assistant" | "error", content }]
const draft = observable("");
const status = observable("checking"); // checking | down | loading | ready
const busy = observable(false);
let request = null;

function checkModel() {
  LLM.health().then(function (s) {
    status.value = s;
    if (s !== "ready") setTimeout(checkModel, 2000);
  });
}
checkModel();

function send() {
  const text = draft.value.trim();
  if (!text || busy.value || status.value !== "ready") return;
  draft.value = "";
  messages.update(function (m) {
    m.push({ role: "user", content: text });
    m.push({ role: "assistant", content: "" });
  });
  busy.value = true;
  const history = messages.value.slice(0, -1)
    .filter(function (m) { return m.role !== "error"; })
    .map(function (m) { return { role: m.role, content: m.content }; });
  request = LLM.chat({
    messages: history,
    onDelta: function (piece) {
      messages.update(function (m) { m[m.length - 1].content += piece; });
    },
    onDone: function () { busy.value = false; request = null; },
    onError: function (err) {
      messages.update(function (m) { m[m.length - 1] = { role: "error", content: err }; });
      busy.value = false;
      request = null;
    },
  });
}

function stop() {
  if (request) request.cancel();
  request = null;
  busy.value = false;
}

function bubble(m) {
  const mine = m.role === "user";
  const text = new Text(m.content || "...", {
    wrap: true,
    color: m.role === "error" ? Theme.bad : Theme.text,
  });
  const box = new Box(text, {
    padding: [8, 12],
    radius: 12,
    background: mine ? mixColor(Theme.accent, Theme.background, 0.7) : Theme.surface,
  });
  // The user's messages sit on the right; replies on the left. Neither spans the full width.
  return new HStack(mine ? [new Spacer(60), new Spacer(), box] : [box, new Spacer(), new Spacer(60)], { align: "top", spacing: 0 });
}

function emptyState() {
  const lines = {
    checking: ["Looking for the model", ""],
    down: ["The model is not running", "Start it with: rocket-llm pull && rocket-llm start"],
    loading: ["The model is loading", "This takes a little while after it starts."],
    ready: ["Ask Gemma anything", "It runs on this machine, in a container with no network."],
  }[status.value];
  return new Box(
    new VStack([
      new Text(lines[0], { style: "title" }),
      new Text(lines[1], { color: Theme.secondary, wrap: true, align: "center" }),
    ], { spacing: 8, align: "center" }),
    { align: "center", flex: true, padding: 24 });
}

function buildUI() {
  const list = messages.value;
  return new VStack([
    list.length
      ? new ScrollView(list.map(bubble), { spacing: 10, padding: [4, 12, 4, 0], stateId: "chat", stickToBottom: true })
      : emptyState(),
    new HStack([
      new TextField(draft, { placeholder: status.value === "ready" ? "Message" : "Waiting for the model", autofocus: true, onSubmit: send }).flex(),
      busy.value
        ? new Button("Stop", stop, { color: Theme.bad })
        : new Button("Send", send, { style: "filled", disabled: status.value !== "ready" || !draft.value.trim() }),
    ], { spacing: 8 }),
  ], { padding: 14, spacing: 12, align: "stretch" });
}

new UIApp(buildUI, { window: { title: "Assistant", appId: "rocket.assistant", width: 760, height: 620 } });
