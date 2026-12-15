// Rocket system services for apps: processes, flatpak, podman and the local model.
// Load with Rocket.load("services.js").
//
// Everything here is built on Rocket.proc.spawn. The system tools are the API:
// flatpak and podman are driven through their command lines, and HTTP (to the
// model server's socket) goes through curl.

// run(argv, { stdin, env }) -> Promise<{ code, out, err }>
function run(argv, options) {
  options = options || {};
  return new Promise(function (resolve) {
    var out = "", err = "";
    try {
      Rocket.proc.spawn(argv, {
        stdin: options.stdin,
        env: options.env,
        onStdout: function (s) { out += s; },
        onStderr: function (s) { err += s; },
        onExit: function (code) { resolve({ code: code, out: out, err: err }); },
      });
    } catch (e) {
      resolve({ code: -1, out: "", err: String(e) });
    }
  });
}

// Start a program that lives on after this app (an app the user launched)
function launch(argv) {
  Rocket.proc.spawn(argv, { detach: true });
}

// Calls onLine for each complete line of a stream that arrives in chunks
function lineSplitter(onLine) {
  var pending = "";
  return function (chunk) {
    pending += chunk;
    var i;
    while ((i = pending.indexOf("\n")) >= 0) {
      onLine(pending.slice(0, i));
      pending = pending.slice(i + 1);
    }
  };
}

var HOME = Rocket.system.env("HOME") || "/root";
var RUNTIME_DIR = Rocket.system.env("XDG_RUNTIME_DIR") || "/tmp";

// ===== ROCKET APPS =====

var RocketApps = {
  dir: Rocket.system.env("ROCKET_APPS") || "/usr/share/rocket/apps",

  // [{ id, name, description, color, file | command }]
  list: function () {
    var text = Rocket.fs.readFile(this.dir + "/apps.json");
    if (!text) return [];
    try { return JSON.parse(text); } catch (e) { return []; }
  },

  // An entry is a Rocket app ("file") or any other program ("command": [argv])
  launch: function (app) {
    if (app.command) launch(app.command);
    else launch(["rocketjs", this.dir + "/" + app.file]);
  },
};

// ===== FLATPAK =====

var Flatpak = {
  // -> Promise<[{ id, name, version, origin }]>
  list: function () {
    return run(["flatpak", "list", "--app", "--columns=application,name,version,origin"]).then(function (r) {
      if (r.code !== 0) return [];
      return r.out.split("\n").filter(function (l) { return l.trim(); }).map(function (l) {
        var f = l.split("\t");
        return { id: f[0], name: f[1] || f[0], version: f[2] || "", origin: f[3] || "" };
      });
    });
  },

  // Path of the app's exported PNG icon, or null (some apps ship only SVG)
  icon: function (id) {
    var roots = [HOME + "/.local/share/flatpak/exports/share/icons/hicolor", "/var/lib/flatpak/exports/share/icons/hicolor"];
    var sizes = ["128x128", "96x96", "64x64", "256x256", "48x48", "512x512"];
    for (var r = 0; r < roots.length; r++) {
      for (var s = 0; s < sizes.length; s++) {
        var p = roots[r] + "/" + sizes[s] + "/apps/" + id + ".png";
        if (Rocket.fs.exists(p)) return p;
      }
    }
    return null;
  },

  launch: function (id) { launch(["flatpak", "run", id]); },

  // -> Promise<[{ id, name, description, version }]>
  search: function (query) {
    return run(["flatpak", "search", "--columns=application,name,description,version", query]).then(function (r) {
      if (r.code !== 0) return [];
      return r.out.split("\n").filter(function (l) { return l.indexOf("\t") > 0; }).map(function (l) {
        var f = l.split("\t");
        return { id: f[0], name: f[1] || f[0], description: f[2] || "", version: f[3] || "" };
      });
    });
  },

  // Installs for this user from flathub. onLine gets flatpak's progress text.
  install: function (id, onLine) {
    return new Promise(function (resolve) {
      var err = "";
      Rocket.proc.spawn(["flatpak", "install", "--user", "-y", "--noninteractive", "flathub", id], {
        onStdout: lineSplitter(function (l) { if (onLine) onLine(l); }),
        onStderr: function (s) { err += s; },
        onExit: function (code) { resolve({ code: code, err: err }); },
      });
    });
  },

  uninstall: function (id) {
    return run(["flatpak", "uninstall", "--user", "-y", "--noninteractive", id]);
  },
};

// ===== PODMAN =====

var Podman = {
  // -> Promise<[{ id, name, image, state, status, labels }]>
  ps: function () {
    return run(["podman", "ps", "-a", "--format", "json"]).then(function (r) {
      if (r.code !== 0) return [];
      var list;
      try { list = JSON.parse(r.out || "[]"); } catch (e) { return []; }
      return list.map(function (c) {
        return {
          id: (c.Id || "").slice(0, 12),
          name: (c.Names && c.Names[0]) || "",
          image: c.Image || "",
          state: c.State || "",
          status: c.Status || "",
          labels: c.Labels || {},
        };
      });
    });
  },

  // exec(container, argv, { stdin, workdir }) -> Promise<{ code, out, err }>
  exec: function (container, argv, options) {
    options = options || {};
    var cmd = ["podman", "exec"];
    if (options.stdin !== undefined) cmd.push("-i");
    if (options.workdir) cmd.push("-w", options.workdir);
    return run(cmd.concat([container], argv), { stdin: options.stdin });
  },

  stop: function (name) { return run(["podman", "stop", "-t", "2", name]); },
  remove: function (name) { return run(["podman", "rm", "-f", "-t", "2", name]); },
  imageExists: function (image) { return run(["podman", "image", "exists", image]).then(function (r) { return r.code === 0; }); },
};

// ===== THE LOCAL MODEL =====
//
// Gemma runs in a container with no network at all; its only way in or out is
// a unix socket in the user's runtime directory. See pods/rocket-llm.container.

var LLM = {
  socket: Rocket.system.env("ROCKET_LLM_SOCKET") || (RUNTIME_DIR + "/rocket-llm/llama.sock"),
  unit: "rocket-llm.service",

  curl: function (args) {
    return ["curl", "-sS", "--unix-socket", this.socket].concat(args);
  },

  // -> Promise<"ready" | "loading" | "down">
  health: function () {
    if (!Rocket.fs.exists(this.socket)) return Promise.resolve("down");
    return run(this.curl(["-m", "3", "-o", "/dev/null", "-w", "%{http_code}", "http://llm/health"])).then(function (r) {
      if (r.out === "200") return "ready";
      if (r.out === "503") return "loading";
      return "down";
    });
  },

  start: function () { return run(["systemctl", "--user", "start", this.unit]); },
  stop: function () { return run(["systemctl", "--user", "stop", this.unit]); },

  // chat({ messages, tools, temperature, maxTokens, onDelta, onDone, onError }) -> { cancel() }
  // Streams an OpenAI-style chat completion. onDelta(text) is called as the
  // reply arrives; onDone({ content, toolCalls, finish }) once at the end.
  chat: function (req) {
    var body = { messages: req.messages, stream: true };
    if (req.tools && req.tools.length) body.tools = req.tools;
    if (req.temperature !== undefined) body.temperature = req.temperature;
    if (req.maxTokens) body.max_tokens = req.maxTokens;

    var content = "", finish = null, toolCalls = [], errText = "", raw = "", done = false;

    function onLine(line) {
      raw += line + "\n";
      if (line.indexOf("data:") !== 0) return;
      var data = line.slice(5).trim();
      if (!data || data === "[DONE]") return;
      var msg;
      try { msg = JSON.parse(data); } catch (e) { return; }
      if (msg.error) { errText = msg.error.message || JSON.stringify(msg.error); return; }
      var choice = msg.choices && msg.choices[0];
      if (!choice) return;
      var delta = choice.delta || {};
      if (delta.content) {
        content += delta.content;
        if (req.onDelta) req.onDelta(delta.content, content);
      }
      // Tool calls arrive in pieces: the name first, then the arguments a few characters at a time
      (delta.tool_calls || []).forEach(function (tc) {
        var i = tc.index || 0;
        if (!toolCalls[i]) toolCalls[i] = { id: tc.id || "call_" + i, name: "", arguments: "" };
        if (tc.id) toolCalls[i].id = tc.id;
        if (tc.function && tc.function.name) toolCalls[i].name += tc.function.name;
        if (tc.function && tc.function.arguments) toolCalls[i].arguments += tc.function.arguments;
      });
      if (choice.finish_reason) finish = choice.finish_reason;
    }

    var pid = Rocket.proc.spawn(
      this.curl(["-N", "-X", "POST", "-H", "Content-Type: application/json", "--data-binary", "@-", "http://llm/v1/chat/completions"]),
      {
        stdin: JSON.stringify(body),
        onStdout: lineSplitter(onLine),
        onStderr: function (s) { errText += s; },
        onExit: function (code) {
          if (done) return;
          done = true;
          if (code !== 0 || (errText && !content && !toolCalls.length)) {
            // A non-streamed JSON body is how the server reports a bad request
            var detail = errText.trim();
            if (!detail) { try { detail = JSON.parse(raw).error.message; } catch (e) { detail = raw.trim().slice(0, 300); } }
            if (req.onError) req.onError(detail || ("curl exited " + code));
            return;
          }
          if (req.onDone) req.onDone({ content: content, toolCalls: toolCalls.filter(function (t) { return t; }), finish: finish });
        },
      });

    return {
      cancel: function () {
        if (done) return;
        done = true;
        Rocket.proc.kill(pid);
      },
    };
  },
};
