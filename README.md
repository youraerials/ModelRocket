# ModelRocket

A minimal desktop on Rocky Linux where the UI is written in a declarative
JavaScript framework, local models run in isolated podman containers, and
existing Linux software runs from Flatpak.

```
Rocky Linux 10 minimal
  labwc                    Wayland compositor: places and decorates windows, nothing else
  rocketjs                 app host: QuickJS + Cairo/Pango, one process per app
    ui_framework.js        declarative components (port of Oriel's framework)
    shell                  wallpaper, panel, launcher - ordinary rocketjs apps
    apps                   Assistant, Pods, Software, UI Demo
  podman (rootless)
    rocket-llm             Gemma 4 under llama.cpp, no network, reached over a unix socket
    rocket-task-*          one container per agent task, workspace mounted at /work
  flatpak                  per-user installs from Flathub
```

## Layout

| Path | What |
| --- | --- |
| `runtime/` | `rocketjs`, the C host. `src/backend_wayland.c` for the real system, `src/backend_headless.c` renders to PNG for tests. QuickJS-ng is vendored. |
| `framework/ui_framework.js` | The UI framework. Loaded before every app. |
| `framework/services.js` | `run`, `Flatpak`, `Podman`, `LLM` for apps (`Rocket.load("services.js")`). |
| `apps/` | The apps and `shell/` (panel, launcher, wallpaper). `apps.json` lists what the launcher shows. |
| `os/kickstart/` | Unattended base install. |
| `os/provision.sh` | Turns a base install into ModelRocket; rerunnable, in stages. |
| `os/rootfs/` | Files copied onto the system: session unit, labwc config, the `rocket`, `rocket-launcher` and `rocket-llm` commands, the model container unit. |
| `vm/` | Development VM on an Apple Silicon Mac (QEMU + HVF). |

## Development VM

Needs `brew install qemu pkgconf` and the Rocky 10 aarch64 minimal ISO in
`vm/iso/` (check it against the `CHECKSUM` file from the same directory on
download.rockylinux.org).

```
vm/vm.sh install        # unattended install from the ISO, about 5 minutes
vm/vm.sh start          # headless; "vm/vm.sh start gui" opens a window
vm/vm.sh provision      # copy the tree in, build and install everything
vm/vm.sh ssh            # shell in the guest (user rocket, sudo without password)
vm/vm.sh shot out.png   # screenshot; also: click X Y, type TEXT, key NAME
```

After changing JavaScript or C: `vm/vm.sh provision runtime`, then restart the
app (or `sudo systemctl restart rocket-session` for the shell).

The Gemma model is fetched separately because it is large:

```
vm/vm.sh ssh rocket-llm pull        # image + gemma-4-E2B Q4_0 (2.8 GB); "pull e4b" for the 4.6 GB model
vm/vm.sh ssh rocket-llm start
vm/vm.sh ssh rocket-llm ask "hello"
```

## Working on the framework without a VM

The headless backend runs anywhere Cairo and Pango are installed, macOS included:

```
make -C runtime
runtime/build/rocketjs --lib framework --headless 720x560 --out /tmp/demo.png \
  --events "300:down:107,123;320:up:107,123;400:text:hello;500:key:Return" apps/demo.js
```

## Writing an app

```js
const count = observable(0);

function buildUI() {
  return new VStack([
    new Text(() => "Count: " + count.value, { style: "title" }),
    new HStack([
      new Button("-", () => count.value--),
      new Button("+", () => count.value++, { style: "filled" }),
    ]),
  ], { padding: 20, spacing: 12 });
}

new UIApp(buildUI, { window: { title: "Counter", width: 320, height: 200 } });
```

Changing an observable rebuilds the UI. Components: `Text`, `Button`,
`TextField`, `Toggle`, `ProgressBar`, `Image`, `Canvas`, `Spacer`, `Divider`,
`Box`, `VStack`, `HStack`, `ZStack`, `ScrollView`. Modifiers: `.flex()`,
`.frame(w, h)`, `.padding(n)`, `.background(color, radius)`, `.onTap(fn)`.
`window.kind` may be `window`, `panel`, `overlay` or `background`.

Run it with `rocketjs counter.js`; add it to `apps/apps.json` to put it in the launcher.

## How the model is isolated

`rocket-llm` is a rootless container started by the user's systemd from
`/etc/containers/systemd/users/rocket-llm.container`: `Network=none`,
read-only root, all capabilities dropped, the model directory mounted
read-only. Apps talk to it through `$XDG_RUNTIME_DIR/rocket-llm/llama.sock`.

In the Pods app the model does not execute anything itself. It asks for a tool
(`run`, `write_file`, `read_file`, `finish`); the app performs it with
`podman exec` inside that task's container, which has no network unless the
task was started with it allowed, and can see only its own workspace under
`~/Rocket/tasks/`.

## Licence

MIT; see `LICENSE`. The bundled QuickJS-ng in `runtime/vendor/quickjs` is also
MIT, under its own copyright (see the `LICENSE` file there). labwc, which the
installer ISO carries as a separate program, is GPL-2.0.
