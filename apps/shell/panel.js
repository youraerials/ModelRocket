// The panel: launcher button, one button per open window, and the clock.
// A layer-shell surface docked to the top edge; windows are kept clear of it.
Rocket.load("services.js");

const PANEL_HEIGHT = 36;
const windows = observable([]);
const clock = observable("");
const llm = observable("down");

function tick() {
  const d = new Date();
  const days = ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"];
  const hh = String(d.getHours()).padStart(2, "0"), mm = String(d.getMinutes()).padStart(2, "0");
  clock.value = days[d.getDay()] + " " + d.getDate() + "  " + hh + ":" + mm;
}
tick();
setInterval(tick, 5000);

function refreshWindows() {
  windows.value = Rocket.toplevels.list();
}

function refreshModel() {
  LLM.health().then(function (s) { llm.value = s; });
}
refreshModel();
setInterval(refreshModel, 10000);

function windowButton(w) {
  const label = fitText(w.title || w.appId || "Window", TypeScale.footnote, 180, Theme.font);
  return new Box(
    new Text(label, { size: TypeScale.footnote, color: w.active ? Theme.text : Theme.secondary }),
    {
      padding: [5, 10],
      radius: 6,
      background: w.active ? Theme.raised : null,
      hoverBackground: Theme.hover,
      // Clicking the focused window's button minimises it, as taskbars do
      onTap: function () { Rocket.toplevels.action(w.id, w.active ? "minimize" : "activate"); },
    });
}

function buildUI() {
  const modelColor = llm.value === "ready" ? Theme.good : llm.value === "loading" ? Theme.warn : Theme.dim;
  return new HStack([
    new Button("Rocket", function () { launch(["rocket-launcher"]); }, { style: "plain", color: Theme.text, font: Theme.bold, padY: 5, padX: 10, size: TypeScale.footnote }),
    new Divider({ vertical: true }).frame(1, 16),
    new HStack(windows.value.map(windowButton), { spacing: 4 }),
    new Spacer(),
    new Canvas(function (x, y, w, h) { Rocket.display.fillCircle(x + w / 2, y + h / 2, 4, modelColor); }, { width: 10, height: 10 }),
    new Text(llm.value === "ready" ? "Gemma" : llm.value === "loading" ? "Gemma loading" : "Gemma off", { size: TypeScale.footnote, color: Theme.secondary }),
    new Spacer(8),
    new Text(clock.value, { size: TypeScale.footnote, color: Theme.text }),
  ], { spacing: 8, padding: [0, 10], align: "center", height: PANEL_HEIGHT });
}

const app = new UIApp(buildUI, {
  backgroundColor: function () { return Theme.surface; },
  window: { kind: "panel", edge: "top", size: PANEL_HEIGHT, exclusive: true, appId: "rocket.panel" },
});
app.onEvent = function (type) { if (type === "toplevels") refreshWindows(); };
refreshWindows();
