// Software: find, install and remove Linux apps from Flathub.
// Apps are installed for this user only, so no administrator rights are needed.
Rocket.load("services.js");

const query = observable("");
const results = observable(null);     // null = nothing searched yet
const installed = observable([]);
const searching = observable(false);
const working = observable({});       // app id -> progress text while installing or removing
const message = observable("");

function refreshInstalled() {
  Flatpak.list().then(function (list) { installed.value = list; });
}
refreshInstalled();

function search() {
  const q = query.value.trim();
  if (!q || searching.value) return;
  searching.value = true;
  message.value = "";
  Flatpak.search(q).then(function (list) {
    searching.value = false;
    results.value = list;
  });
}

function isInstalled(id) {
  return installed.value.some(function (a) { return a.id === id; });
}

function install(app) {
  working.update(function (w) { w[app.id] = "Starting"; });
  Flatpak.install(app.id, function (line) {
    const text = line.trim();
    if (text) working.update(function (w) { w[app.id] = text.slice(0, 60); });
  }).then(function (r) {
    working.update(function (w) { delete w[app.id]; });
    message.value = r.code === 0 ? app.name + " installed. It is in the launcher." : "Could not install " + app.name + ": " + r.err.trim().split("\n").pop();
    refreshInstalled();
  });
}

function remove(app) {
  working.update(function (w) { w[app.id] = "Removing"; });
  Flatpak.uninstall(app.id).then(function (r) {
    working.update(function (w) { delete w[app.id]; });
    message.value = r.code === 0 ? app.name + " removed." : "Could not remove " + app.name + ".";
    refreshInstalled();
  });
}

function appRow(app, have) {
  const busy = working.value[app.id];
  let action;
  if (busy) action = new Text(busy, { size: TypeScale.footnote, color: Theme.warn, truncate: true }).frame(220);
  else if (have) action = new HStack([
    new Button("Open", function () { Flatpak.launch(app.id); }),
    new Button("Remove", function () { remove(app); }, { style: "plain", color: Theme.bad }),
  ], { spacing: 6 });
  else action = new Button("Install", function () { install(app); }, { style: "filled" });

  return new Box(
    new HStack([
      new Image(Flatpak.icon(app.id), { width: 36, fallback: app.name.charAt(0).toUpperCase(), tint: Theme.warn }),
      new VStack([
        new Text(app.name, { style: "headline", truncate: true }),
        new Text(app.description || app.id, { style: "caption", color: Theme.secondary, truncate: true }),
      ], { spacing: 2 }).flex(),
      action,
    ], { spacing: 12, align: "center" }),
    { padding: [8, 12], radius: Theme.radius, background: Theme.surface, stretch: true });
}

function buildUI() {
  let body;
  if (searching.value) {
    body = new Box(new Text("Searching Flathub", { color: Theme.secondary }), { align: "center", flex: true });
  } else if (results.value !== null) {
    body = results.value.length
      ? new ScrollView(results.value.map(function (a) { return appRow(a, isInstalled(a.id)); }), { spacing: 6, padding: [0, 12, 0, 0], stateId: "results" })
      : new Box(new Text("Nothing found for that search", { color: Theme.secondary }), { align: "center", flex: true });
  } else if (installed.value.length) {
    body = new ScrollView(
      [new Text("Installed", { style: "caption", color: Theme.secondary })].concat(installed.value.map(function (a) { return appRow(a, true); })),
      { spacing: 6, padding: [0, 12, 0, 0], stateId: "installed" });
  } else {
    body = new Box(new Text("Search Flathub for an app to install.", { color: Theme.dim }), { align: "center", flex: true });
  }

  return new VStack([
    new HStack([
      new TextField(query, { placeholder: "Search Flathub", autofocus: true, onSubmit: search }).flex(),
      new Button("Search", search, { style: "filled", disabled: !query.value.trim() }),
      results.value !== null ? new Button("Installed", function () { results.value = null; }) : null,
    ], { spacing: 8 }),
    message.value ? new Text(message.value, { size: TypeScale.footnote, color: Theme.secondary, wrap: true }) : null,
    body,
  ], { padding: 14, spacing: 12, align: "stretch" });
}

new UIApp(buildUI, { window: { title: "Software", appId: "rocket.software", width: 760, height: 600 } });
