// Framework demo: state, layout, text entry and scrolling in one window.

const count = observable(0);
const name = observable("");
const dark = observable(true);
const items = observable(["Wayland surface", "QuickJS runtime", "Cairo drawing"]);

function row(label, i) {
  return new Box(
    new HStack([
      new Text(String(i + 1), { color: Theme.secondary, mono: true }),
      new Text(label),
      new Spacer(),
      new Button("Remove", () => items.update(a => a.splice(i, 1)), { style: "plain", color: Theme.bad }),
    ], { spacing: 12 }),
    { padding: [6, 12], background: Theme.surface, radius: Theme.radius });
}

function buildUI() {
  return new VStack([
    new Text("Rocket UI", { style: "largeTitle" }),
    new Text("Declarative components over an immediate-mode canvas. Resize the window: the layout follows.",
      { color: Theme.secondary, wrap: true }),
    new Divider(),
    new HStack([
      new Button("-", () => count.value--),
      new Text(() => String(count.value), { style: "title", mono: true }),
      new Button("+", () => count.value++),
      new Spacer(),
      new Text("Enabled", { color: Theme.secondary }),
      new Toggle(dark),
    ], { spacing: 12 }),
    new ProgressBar(() => (count.value % 11) / 10),
    new HStack([
      new TextField(name, {
        placeholder: "Add an item and press Return",
        autofocus: true,
        onSubmit: (t) => { if (t.trim()) { items.update(a => a.push(t.trim())); name.value = ""; } },
      }).flex(),
      new Button("Add", () => { if (name.value.trim()) { items.update(a => a.push(name.value.trim())); name.value = ""; } }, { style: "filled" }),
    ], { spacing: 8 }),
    new ScrollView(items.value.map(row), { spacing: 6, stateId: "items" }),
    new Text(() => items.value.length + " items", { style: "caption", color: Theme.secondary }),
  ], { padding: 20, spacing: 14, align: "stretch" });
}

new UIApp(buildUI, { window: { title: "Rocket Demo", appId: "rocket.demo", width: 720, height: 560 } });
