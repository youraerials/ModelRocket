// The launcher: a fullscreen overlay listing Rocket apps and installed
// flatpak apps. Type to filter, Return starts the first match, Escape closes.
Rocket.load("services.js");

const query = observable("");
const flatpaks = observable([]);
const rocketApps = RocketApps.list();

Flatpak.list().then(function (list) { flatpaks.value = list; });

function entries() {
  const all = rocketApps.map(function (a) {
    return { name: a.name, detail: a.description, color: a.color, icon: null, start: function () { RocketApps.launch(a); } };
  }).concat(flatpaks.value.map(function (f) {
    return { name: f.name, detail: f.id, color: Theme.secondary, icon: Flatpak.icon(f.id), start: function () { Flatpak.launch(f.id); } };
  }));
  const q = query.value.trim().toLowerCase();
  if (!q) return all;
  return all.filter(function (e) { return e.name.toLowerCase().indexOf(q) >= 0 || e.detail.toLowerCase().indexOf(q) >= 0; });
}

function start(entry) {
  entry.start();
  Rocket.window.close();
}

function tile(entry, first) {
  return new Box(
    new HStack([
      new Image(entry.icon, { width: 40, fallback: entry.name.charAt(0).toUpperCase(), tint: entry.color }),
      new VStack([
        new Text(entry.name, { style: "headline", truncate: true }),
        new Text(entry.detail, { style: "caption", color: Theme.secondary, truncate: true }),
      ], { spacing: 2 }).flex(),
    ], { spacing: 12, align: "center" }),
    {
      padding: [10, 12],
      radius: 10,
      background: first && query.value ? Theme.raised : null,
      hoverBackground: Theme.hover,
      stretch: true,
      onTap: function () { start(entry); },
    });
}

function buildUI() {
  const list = entries();
  const card = new Box(
    new VStack([
      new TextField(query, {
        placeholder: "Search apps",
        autofocus: true,
        size: 17,
        onSubmit: function () { if (list.length) start(list[0]); },
      }),
      list.length
        ? new ScrollView(list.map(function (e, i) { return tile(e, i === 0); }), { spacing: 2, stateId: "launcher" })
        : new Box(new Text("No apps match", { color: Theme.secondary }), { padding: 24, align: "center", flex: true }),
    ], { spacing: 12, align: "stretch" }),
    { padding: 16, radius: 14, background: Theme.surface, border: Theme.border, width: 520, height: 520 });

  // The area around the card closes the launcher
  return new ZStack([
    new Canvas(function () {}, { flex: true, onTap: function () { Rocket.window.close(); } }),
    card,
  ], { align: "center" });
}

new UIApp(buildUI, {
  backgroundColor: function () { return Theme.overlay; },
  window: { kind: "overlay", width: 0, height: 0, keyboard: true, appId: "rocket.launcher" },
  onKey: function (name) { if (name === "Escape") Rocket.window.close(); },
});
