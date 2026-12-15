// Rocket UI Framework - declarative UI with observable state.
//
// The desktop port of Oriel's ui_framework.js (Oriel-esp32-s3/js_lib). The
// vocabulary is the same - observable(), Text, Button, Spacer, VStack, HStack,
// ScrollView, UIApp - and so is the model: a build function returns a tree of
// components, the tree lays itself out and draws with immediate-mode calls.
//
// What changed for a large, resizable screen with a mouse and a keyboard:
//   - layout is two passes, measure(maxW, maxH) then place(x, y, w, h), with
//     flexible children (Spacer(), .flex()) so a tree fills any window size
//   - input arrives as events instead of a polled touch point; there is hover,
//     keyboard focus, text entry and wheel scrolling
//   - a change to any observable rebuilds the UI; nothing is drawn unless
//     something changed
// The round-display components (Face, Ring, Dial, Roll...) are not ported:
// they are built on a circle's centre and rim.

var D = Rocket.display;

// Enough of the Oriel namespace for simple device sketches to draw here
var Oriel = { display: Rocket.display, system: Rocket.system };

// ===== THEME =====

var Theme = {
  background: "#0D1117",
  surface: "#161B22",
  raised: "#21262D",
  hover: "#30363D",
  border: "#30363D",
  text: "#E6EDF3",
  secondary: "#8B949E",
  dim: "#484F58",
  track: "#1C2128",
  accent: "#58A6FF",
  accentText: "#0D1117",
  good: "#3FB950",
  warn: "#D29922",
  bad: "#F85149",
  font: "Sans",
  bold: "Sans Bold",
  mono: "Monospace",
  radius: 8,
};

// ----- theme file -----
// The values above are only the fallback. The look of the whole system comes
// from one JSON file, the first of these that exists:
//   $ROCKET_THEME, ~/.config/rocket/theme.json, /etc/rocket/theme.json
// { "name", "scheme": "dark" | "light",
//   "colors": { background, surface, ..., wallpaper, wallpaperGlow, overlay },
//   "fonts": { "regular", "bold", "mono" }, "radius": 8 }
// The same file is turned into the compositor's window decorations by the
// rocket-theme command. Running apps notice a change to it and redraw.

Theme.name = "Built-in";
Theme.scheme = "dark";
Theme.wallpaper = "#0A0D12";
Theme.wallpaperGlow = "#58A6FF";
Theme.overlay = "#0A0D12B8";

var ThemeFile = {
  path: null,
  mtime: 0,

  candidates: function () {
    var list = [];
    var env = Rocket.system.env("ROCKET_THEME");
    var home = Rocket.system.env("HOME");
    if (env) list.push(env);
    if (home) list.push(home + "/.config/rocket/theme.json");
    list.push("/etc/rocket/theme.json");
    return list;
  },

  find: function () {
    var list = this.candidates();
    for (var i = 0; i < list.length; i++) if (Rocket.fs.exists(list[i])) return list[i];
    return null;
  },

  // Copy a theme object's values over Theme. Unknown keys are kept too, so a
  // theme may carry extra colours for apps that look for them.
  apply: function (t) {
    var k;
    if (typeof t.name === "string") Theme.name = t.name;
    if (t.scheme === "dark" || t.scheme === "light") Theme.scheme = t.scheme;
    var colors = t.colors || {};
    for (k in colors) {
      if (typeof colors[k] === "string" && /^#([0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/.test(colors[k])) Theme[k] = colors[k];
      else Rocket.system.logWarn("theme: ignoring colour " + k + " (want #RRGGBB or #RRGGBBAA)");
    }
    var fonts = t.fonts || {};
    if (typeof fonts.regular === "string") Theme.font = fonts.regular;
    if (typeof fonts.bold === "string") Theme.bold = fonts.bold;
    if (typeof fonts.mono === "string") Theme.mono = fonts.mono;
    if (typeof t.radius === "number") Theme.radius = t.radius;
  },

  // Returns true when a theme was read
  load: function () {
    var path = this.find();
    this.path = path;
    this.mtime = path ? Rocket.fs.mtime(path) : 0;
    if (!path) return false;
    var text = Rocket.fs.readFile(path);
    try {
      this.apply(JSON.parse(text));
      return true;
    } catch (e) {
      Rocket.system.logWarn("theme: cannot read " + path + ": " + e);
      return false;
    }
  },

  // Called on a timer: reload when the active file changed, appeared or went away
  check: function () {
    var path = this.find();
    var mtime = path ? Rocket.fs.mtime(path) : 0;
    if (path === this.path && mtime === this.mtime) return;
    if (this.load()) {
      _measureCache.clear();
      if (UIApp.current) UIApp.current.rebuildUI();
    }
  },
};
ThemeFile.load();
setInterval(function () { ThemeFile.check(); }, 1500);

// Text styles, in pixels
var TypeScale = { caption: 12, footnote: 13, body: 15, headline: 15, title: 20, largeTitle: 28, display: 40, hero: 64 };
var BoldStyles = { headline: true, title: true, largeTitle: true, display: true, hero: true };

function styleSize(options) {
  if (options.size) return options.size;
  if (options.style && TypeScale[options.style]) return TypeScale[options.style];
  return TypeScale.body;
}

function styleFont(options) {
  if (options.font) return options.font;
  if (options.mono) return Theme.mono;
  if (options.bold || (options.style && BoldStyles[options.style])) return Theme.bold;
  return Theme.font;
}

// ===== STATE =====

// Component state that survives rebuilds (scroll offsets, cursors), by id
var ComponentStateRegistry = (function () {
  var stateStore = {};
  return {
    saveState: function (id, state) { stateStore[id] = state; },
    restoreState: function (id) { return stateStore[id] || null; },
    clearAll: function () { stateStore = {}; },
  };
})();

// observable(initial): .value to read, .value = x or .set(x) to change,
// .onChange(fn) to listen. Any change also rebuilds the running UIApp.
function observable(initialValue) {
  const listeners = [];
  let value = initialValue;
  function changed() {
    listeners.forEach(cb => cb(value));
    if (UIApp.current) UIApp.current.rebuildUI();
  }
  return new Proxy({}, {
    get(target, prop) {
      if (prop === "value") return value;
      if (prop === "onChange") return (callback) => { listeners.push(callback); };
      if (prop === "set") return (newValue) => { if (value !== newValue) { value = newValue; changed(); } };
      // update(fn): change an object or array in place, then notify
      if (prop === "update") return (fn) => { fn(value); changed(); };
      if (prop === "isObservable") return true;
      return value[prop];
    },
    set(target, prop, newValue) {
      if (prop === "value") {
        if (value !== newValue) { value = newValue; changed(); }
      } else if (value[prop] !== newValue) {
        value[prop] = newValue;
        changed();
      }
      return true;
    },
  });
}

function resolve(v) { return typeof v === "function" ? v() : v; }

// ===== HELPERS =====

var _measureCache = new Map();
function measureText(text, size, font) {
  var key = size + "|" + (font || "") + "|" + text;
  var m = _measureCache.get(key);
  if (!m) {
    if (_measureCache.size > 4000) _measureCache.clear();
    m = D.measureText(text, size, font || Theme.font);
    _measureCache.set(key, m);
  }
  return m;
}

// Blend two "#RRGGBB" colours; t = 0 gives a, t = 1 gives b
function mixColor(a, b, t) {
  var pa = parseInt(a.slice(1, 7), 16), pb = parseInt(b.slice(1, 7), 16);
  var out = 0;
  for (var shift = 16; shift >= 0; shift -= 8) {
    var ca = (pa >> shift) & 255, cb = (pb >> shift) & 255;
    out |= Math.round(ca + (cb - ca) * t) << shift;
  }
  return "#" + out.toString(16).padStart(6, "0");
}

function fitText(text, size, maxWidth, font) {
  if (measureText(text, size, font).width <= maxWidth) return text;
  var s = text;
  while (s.length > 1) {
    s = s.slice(0, -1);
    if (measureText(s + "...", size, font).width <= maxWidth) return s + "...";
  }
  return s;
}

function requestRender() {
  if (UIApp.current) UIApp.current.setNeedsRender();
}

// padding: a number, or [vertical, horizontal], or [top, right, bottom, left]
function edges(p) {
  if (!p) return { t: 0, r: 0, b: 0, l: 0 };
  if (typeof p === "number") return { t: p, r: p, b: p, l: p };
  if (p.length === 2) return { t: p[0], r: p[1], b: p[0], l: p[1] };
  return { t: p[0], r: p[1], b: p[2], l: p[3] };
}

// ===== COMPONENT =====

class Component {
  constructor() {
    this.x = 0;
    this.y = 0;
    this.width = 0;
    this.height = 0;
    this.children = [];
    this.flexGrow = 0;
    this.fixedWidth = null;
    this.fixedHeight = null;
  }

  // ----- modifiers (chainable) -----

  flex(n) { this.flexGrow = n === undefined ? 1 : n; return this; }
  frame(w, h) {
    if (w !== undefined && w !== null) this.fixedWidth = w;
    if (h !== undefined && h !== null) this.fixedHeight = h;
    return this;
  }
  padding(p) { return new Box(this, { padding: p === undefined ? 12 : p }); }
  background(color, radius) { return new Box(this, { background: color, radius: radius }); }
  onTap(fn) { return new Box(this, { onTap: fn }); }

  // ----- layout -----

  // Set this.width / this.height to the size wanted within the limits.
  // Either limit may be Infinity (inside a scroll view).
  measure(maxW, maxH) {}

  // Take the final rectangle and position children
  place(x, y, w, h) {
    this.x = x; this.y = y; this.width = w; this.height = h;
  }

  setBounds(x, y, width, height) { this.x = x; this.y = y; this.width = width; this.height = height; }

  // Measure a child, honouring its .frame()
  static sizeChild(child, maxW, maxH) {
    var fw = child.fixedWidth, fh = child.fixedHeight;
    child.measure(fw !== null ? fw : maxW, fh !== null ? fh : maxH);
    if (fw !== null) child.width = fw;
    if (fh !== null) child.height = fh;
  }

  // ----- drawing and input -----

  render() {
    for (var i = 0; i < this.children.length; i++) this.children[i].render();
  }

  hitTest(px, py) {
    return px >= this.x && px < this.x + this.width && py >= this.y && py < this.y + this.height;
  }

  // Every component under the point, in drawing order (the last is on top)
  collectAt(px, py, out) {
    var inside = this.hitTest(px, py);
    if (!inside && this.clipsChildren) return;
    if (inside) out.push(this);
    for (var i = 0; i < this.children.length; i++) this.children[i].collectAt(px, py, out);
  }

  // Depth-first walk
  walk(fn) {
    fn(this);
    for (var i = 0; i < this.children.length; i++) this.children[i].walk(fn);
  }
}

// ===== TEXT =====

// new Text("label" | () => string, { style, size, color, bold, mono, font, wrap, maxLines, align })
class Text extends Component {
  constructor(text, options = {}) {
    super();
    this.getText = typeof text === "function" ? text : () => text;
    this.size = styleSize(options);
    this.font = styleFont(options);
    this.color = options.color || Theme.text;
    this.bgColor = options.bgColor;
    this.wrap = !!options.wrap || !!options.maxLines;
    this.maxLines = options.maxLines || 0;
    this.align = options.align === "center" ? 1 : options.align === "right" ? 2 : 0;
    this.truncate = !!options.truncate;
  }

  measure(maxW, maxH) {
    var text = String(this.getText());
    if (this.wrap && isFinite(maxW)) {
      var m = D.measureTextBox(Math.max(1, maxW), text, this.size, this.font, this.maxLines);
      // Centred and right-aligned text needs the whole width to align within
      this.width = this.align ? maxW : Math.min(maxW, m.width);
      this.height = m.height;
    } else {
      var s = measureText(text, this.size, this.font);
      this.width = this.truncate && isFinite(maxW) ? Math.min(s.width, maxW) : s.width;
      this.height = s.height;
    }
  }

  render() {
    var text = String(this.getText());
    var color = resolve(this.color);
    if (this.bgColor) D.fillRect(this.x, this.y, this.width, this.height, this.bgColor);
    if (this.wrap) {
      D.drawTextBox(this.x, this.y, Math.max(1, this.width), text, color, this.size, this.font, this.maxLines, this.align);
    } else {
      if (this.truncate) text = fitText(text, this.size, this.width, this.font);
      D.drawText(this.x, this.y, text, color, this.size, undefined, this.font);
    }
  }
}

// ===== BUTTON =====

// new Button("label" | () => string, onClick, { style, color, textColor, size, disabled })
// style: "filled" (the main action), "tinted" (default), "plain" (text only)
class Button extends Component {
  constructor(label, onClick, options = {}) {
    super();
    this.getLabel = typeof label === "function" ? label : () => label;
    this.onClick = onClick;
    this.variant = options.variant || (options.style === "filled" || options.style === "plain" || options.style === "tinted" ? options.style : "tinted");
    this.color = options.color || Theme.accent;
    this.textColor = options.textColor || null;
    this.size = options.size || TypeScale.body;
    this.font = options.font || Theme.font;
    this.padX = options.padX !== undefined ? options.padX : 14;
    this.padY = options.padY !== undefined ? options.padY : 7;
    this.radius = options.radius !== undefined ? options.radius : Theme.radius;
    this.disabled = options.disabled || false;
    this.interactive = true;
    this.hoverable = true;
    this.pressed = false;
    this.hovered = false;
  }

  measure(maxW, maxH) {
    var m = measureText(String(this.getLabel()), this.size, this.font);
    this.width = m.width + this.padX * 2;
    this.height = m.height + this.padY * 2;
  }

  render() {
    var disabled = resolve(this.disabled);
    var label = String(this.getLabel());
    var bg = null, fg = this.color;
    if (this.variant === "filled") {
      bg = this.pressed ? mixColor(this.color, "#000000", 0.25) : this.hovered ? mixColor(this.color, "#FFFFFF", 0.12) : this.color;
      fg = this.textColor || Theme.accentText;
    } else if (this.variant === "tinted") {
      bg = this.pressed ? Theme.border : this.hovered ? Theme.hover : Theme.raised;
      fg = this.textColor || this.color;
    } else {
      bg = this.pressed ? Theme.hover : this.hovered ? Theme.raised : null;
      fg = this.textColor || this.color;
    }
    if (disabled) { fg = Theme.dim; if (bg) bg = Theme.track; }
    if (bg) D.fillRoundRect(this.x, this.y, this.width, this.height, this.radius, bg);
    var m = measureText(label, this.size, this.font);
    D.drawText(Math.round(this.x + (this.width - m.width) / 2), Math.round(this.y + (this.height - m.height) / 2), label, fg, this.size, undefined, this.font);
  }

  handleTouch(x, y) {
    if (resolve(this.disabled)) return false;
    this.pressed = true;
    return true;
  }

  // A click is a press and a release on the same button
  release(x, y) {
    var was = this.pressed;
    this.pressed = false;
    if (was && this.hitTest(x, y) && this.onClick) this.onClick();
  }
}

// ===== SPACER / DIVIDER =====

// new Spacer(16) is a fixed gap; new Spacer() takes all the room that is left
class Spacer extends Component {
  constructor(size) {
    super();
    this.size = size;
    if (size === undefined) this.flexGrow = 1;
  }
  measure(maxW, maxH) {
    this.width = this.size || 0;
    this.height = this.size || 0;
  }
  render() {}
}

class Divider extends Component {
  constructor(options = {}) {
    super();
    this.color = options.color || Theme.border;
    this.vertical = !!options.vertical;
    this.stretch = true;
  }
  measure(maxW, maxH) {
    this.width = this.vertical ? 1 : (isFinite(maxW) ? maxW : 0);
    this.height = this.vertical ? (isFinite(maxH) ? maxH : 0) : 1;
  }
  render() { D.fillRect(this.x, this.y, this.width, this.height, this.color); }
}

// ===== STACKS =====

// Shared by VStack and HStack: `main` is the axis children are laid along.
class Stack extends Component {
  constructor(children, options, vertical) {
    super();
    this.children = (children || []).filter(function (c) { return c; });
    this.vertical = vertical;
    this.spacing = options.spacing !== undefined ? options.spacing : 8;
    this.pad = edges(options.padding);
    // Cross-axis alignment. VStack: left | center | right | stretch. HStack: top | center | bottom | stretch.
    this.align = options.align || (vertical ? "left" : "center");
    if (options.flex) this.flexGrow = options.flex === true ? 1 : options.flex;
    if (options.width !== undefined) this.fixedWidth = options.width;
    if (options.height !== undefined) this.fixedHeight = options.height;
  }

  // Sizes every child for the given inner box; returns the main-axis total
  // and the largest cross-axis size.
  sizeChildren(innerMain, innerCross) {
    var kids = this.children, v = this.vertical;
    var used = 0, cross = 0, flexTotal = 0;
    var gaps = Math.max(0, kids.length - 1) * this.spacing;
    for (var i = 0; i < kids.length; i++) {
      var c = kids[i];
      if (c.flexGrow > 0) { flexTotal += c.flexGrow; continue; }
      var left = Math.max(0, innerMain - used - gaps);
      if (v) Component.sizeChild(c, innerCross, left); else Component.sizeChild(c, left, innerCross);
      // A fixed spacer is a gap along the stack only
      if (c instanceof Spacer) { if (v) c.width = 0; else c.height = 0; }
      used += v ? c.height : c.width;
      cross = Math.max(cross, v ? c.width : c.height);
    }
    var spare = isFinite(innerMain) ? Math.max(0, innerMain - used - gaps) : 0;
    for (var j = 0; j < kids.length; j++) {
      var f = kids[j];
      if (!(f.flexGrow > 0)) continue;
      var share = flexTotal > 0 ? Math.floor(spare * f.flexGrow / flexTotal) : 0;
      if (v) { Component.sizeChild(f, innerCross, share); f.height = f.fixedHeight !== null ? f.fixedHeight : share; }
      else { Component.sizeChild(f, share, innerCross); f.width = f.fixedWidth !== null ? f.fixedWidth : share; }
      used += v ? f.height : f.width;
      cross = Math.max(cross, v ? f.width : f.height);
    }
    return { main: used + gaps, cross: cross, flexTotal: flexTotal };
  }

  measure(maxW, maxH) {
    var p = this.pad, v = this.vertical;
    var innerW = maxW - p.l - p.r, innerH = maxH - p.t - p.b;
    var s = this.sizeChildren(v ? innerH : innerW, v ? innerW : innerH);
    var mainSize = s.main + (v ? p.t + p.b : p.l + p.r);
    var crossSize = s.cross + (v ? p.l + p.r : p.t + p.b);
    var maxMain = v ? maxH : maxW, maxCross = v ? maxW : maxH;
    // A stack with a flexible child fills its main axis; a stretch stack fills its cross axis
    if (s.flexTotal > 0 && isFinite(maxMain)) mainSize = maxMain;
    if (this.align === "stretch" && isFinite(maxCross)) crossSize = maxCross;
    this.width = v ? crossSize : mainSize;
    this.height = v ? mainSize : crossSize;
  }

  place(x, y, w, h) {
    super.place(x, y, w, h);
    var p = this.pad, v = this.vertical, kids = this.children;
    var innerW = Math.max(0, w - p.l - p.r), innerH = Math.max(0, h - p.t - p.b);
    this.sizeChildren(v ? innerH : innerW, v ? innerW : innerH);
    var pos = v ? y + p.t : x + p.l;
    var innerCross = v ? innerW : innerH;
    for (var i = 0; i < kids.length; i++) {
      var c = kids[i];
      var cMain = v ? c.height : c.width, cCross = v ? c.width : c.height;
      var stretch = this.align === "stretch" || c.stretch;
      var fixedCross = v ? c.fixedWidth : c.fixedHeight;
      if (stretch && fixedCross === null) cCross = innerCross;
      cCross = Math.min(cCross, innerCross);
      var off = 0;
      if (this.align === "center") off = (innerCross - cCross) / 2;
      else if (this.align === "right" || this.align === "bottom") off = innerCross - cCross;
      off = Math.round(off);
      if (v) c.place(x + p.l + off, pos, cCross, cMain);
      else c.place(pos, y + p.t + off, cMain, cCross);
      pos += cMain + this.spacing;
    }
  }
}

class VStack extends Stack {
  constructor(children, options = {}) { super(children, options, true); }
}

class HStack extends Stack {
  constructor(children, options = {}) { super(children, options, false); }
}

// Children drawn on top of each other, each aligned within the largest
class ZStack extends Component {
  constructor(children, options = {}) {
    super();
    this.children = (children || []).filter(function (c) { return c; });
    this.align = options.align || "center";   // center | topLeft | stretch
  }
  measure(maxW, maxH) {
    var w = 0, h = 0;
    for (var i = 0; i < this.children.length; i++) {
      Component.sizeChild(this.children[i], maxW, maxH);
      w = Math.max(w, this.children[i].width);
      h = Math.max(h, this.children[i].height);
    }
    this.width = this.align === "stretch" && isFinite(maxW) ? maxW : w;
    this.height = this.align === "stretch" && isFinite(maxH) ? maxH : h;
  }
  place(x, y, w, h) {
    super.place(x, y, w, h);
    for (var i = 0; i < this.children.length; i++) {
      var c = this.children[i];
      if (this.align === "stretch") { Component.sizeChild(c, w, h); c.place(x, y, w, h); }
      else if (this.align === "topLeft") c.place(x, y, c.width, c.height);
      else c.place(Math.round(x + (w - c.width) / 2), Math.round(y + (h - c.height) / 2), c.width, c.height);
    }
  }
}

// ===== BOX =====

// One child with padding, a background, a border, and optionally a tap action.
// new Box(child, { padding, background, radius, border, width, height, onTap, hoverBackground, align })
class Box extends Component {
  constructor(child, options = {}) {
    super();
    this.child = child;
    this.children = child ? [child] : [];
    this.pad = edges(options.padding);
    this.bg = options.background || null;
    this.radius = options.radius !== undefined ? options.radius : 0;
    this.border = options.border || null;
    this.hoverBg = options.hoverBackground || null;
    this.align = options.align || "fill";   // fill | center | left
    this.tap = options.onTap || null;
    if (options.width !== undefined) this.fixedWidth = options.width;
    if (options.height !== undefined) this.fixedHeight = options.height;
    if (options.flex) this.flexGrow = options.flex === true ? 1 : options.flex;
    if (child && child.flexGrow && !this.flexGrow) this.flexGrow = child.flexGrow;
    if (options.stretch) this.stretch = true;
    if (this.tap) { this.interactive = true; this.hoverable = true; }
    this.pressed = false;
    this.hovered = false;
  }

  measure(maxW, maxH) {
    var p = this.pad;
    if (this.child) {
      Component.sizeChild(this.child, maxW - p.l - p.r, maxH - p.t - p.b);
      this.width = this.child.width + p.l + p.r;
      this.height = this.child.height + p.t + p.b;
    } else {
      this.width = p.l + p.r;
      this.height = p.t + p.b;
    }
  }

  place(x, y, w, h) {
    super.place(x, y, w, h);
    if (!this.child) return;
    var p = this.pad, c = this.child;
    var iw = Math.max(0, w - p.l - p.r), ih = Math.max(0, h - p.t - p.b);
    Component.sizeChild(c, iw, ih);
    if (this.align === "center") c.place(Math.round(x + p.l + (iw - c.width) / 2), Math.round(y + p.t + (ih - c.height) / 2), Math.min(c.width, iw), Math.min(c.height, ih));
    else if (this.align === "left") c.place(x + p.l, Math.round(y + p.t + (ih - c.height) / 2), Math.min(c.width, iw), Math.min(c.height, ih));
    else c.place(x + p.l, y + p.t, iw, ih);
  }

  render() {
    var bg = resolve(this.bg);
    if (this.tap && this.hoverBg && (this.hovered || this.pressed)) bg = this.hoverBg;
    if (bg) D.fillRoundRect(this.x, this.y, this.width, this.height, this.radius, bg);
    var border = resolve(this.border);
    if (border) D.drawRoundRect(this.x, this.y, this.width, this.height, this.radius, border, 1);
    if (this.child) this.child.render();
  }

  handleTouch(x, y) { this.pressed = true; return true; }
  release(x, y) {
    var was = this.pressed;
    this.pressed = false;
    if (was && this.hitTest(x, y) && this.tap) this.tap();
  }
}

// ===== SCROLLVIEW =====

// Vertical scrolling. new ScrollView(children, { spacing, padding, align, stateId, stickToBottom })
// Fills the space it is given (flex) and clips its content.
class ScrollView extends Component {
  constructor(children, options = {}) {
    super();
    var list = Array.isArray(children) ? children : [children];
    this.content = new VStack(list, { spacing: options.spacing, padding: options.padding, align: options.align || "stretch" });
    this.children = [this.content];
    this.clipsChildren = true;
    this.flexGrow = options.flex === undefined ? 1 : options.flex;
    this.stretch = true;
    this.stateId = options.stateId || UIApp.autoId("scroll");
    this.stickToBottom = !!options.stickToBottom;
    var saved = ComponentStateRegistry.restoreState(this.stateId);
    this.scrollOffset = saved ? saved.scrollOffset : 0;      // 0 at the top, positive scrolled down
    this.atBottom = saved ? saved.atBottom : this.stickToBottom;
    this.contentHeight = 0;
    this.hoverable = true;
    this.hovered = false;
  }

  saveState() {
    ComponentStateRegistry.saveState(this.stateId, { scrollOffset: this.scrollOffset, atBottom: this.atBottom });
  }

  maxScroll() { return Math.max(0, this.contentHeight - this.height); }

  measure(maxW, maxH) {
    this.content.measure(maxW, Infinity);
    this.width = isFinite(maxW) ? maxW : this.content.width;
    this.height = isFinite(maxH) ? Math.min(maxH, this.content.height) : this.content.height;
  }

  place(x, y, w, h) {
    super.place(x, y, w, h);
    this.content.measure(w, Infinity);
    this.contentHeight = this.content.height;
    var max = this.maxScroll();
    if (this.stickToBottom && this.atBottom) this.scrollOffset = max;
    this.scrollOffset = Math.max(0, Math.min(max, this.scrollOffset));
    this.content.place(x, y - Math.round(this.scrollOffset), w, this.contentHeight);
    this.saveState();
  }

  handleScroll(x, y, dx, dy) {
    var max = this.maxScroll();
    if (max <= 0) return false;
    var next = Math.max(0, Math.min(max, this.scrollOffset + dy));
    if (next === this.scrollOffset) return false;   // at the end: let an outer scroll view have it
    this.scrollOffset = next;
    this.atBottom = next >= max - 1;
    this.saveState();
    if (UIApp.current) UIApp.current.setNeedsLayout();
    return true;
  }

  render() {
    D.pushClip(this.x, this.y, this.width, this.height);
    // Only rows that are on screen are drawn
    var rows = this.content.children, top = this.y, bottom = this.y + this.height;
    for (var i = 0; i < rows.length; i++) {
      var r = rows[i];
      if (r.y + r.height >= top && r.y <= bottom) r.render();
    }
    D.popClip();
    var max = this.maxScroll();
    if (max > 0) {
      var track = this.height - 8;
      var thumb = Math.max(24, track * this.height / this.contentHeight);
      var ty = this.y + 4 + (track - thumb) * (this.scrollOffset / max);
      D.fillRoundRect(this.x + this.width - 7, ty, 4, thumb, 2, this.hovered ? Theme.secondary : Theme.dim, this.hovered ? 200 : 130);
    }
  }
}

// ===== TEXT FIELD =====

// One line of editable text bound to an observable string.
// new TextField(observable, { placeholder, onSubmit, id, secure, size, mono, autofocus })
class TextField extends Component {
  constructor(binding, options = {}) {
    super();
    this.binding = binding;
    this.placeholder = options.placeholder || "";
    this.onSubmit = options.onSubmit || null;
    this.secure = !!options.secure;
    this.size = options.size || TypeScale.body;
    this.font = options.mono ? Theme.mono : (options.font || Theme.font);
    this.id = options.id || UIApp.autoId("field");
    this.padX = 10;
    this.padY = 8;
    this.interactive = true;
    this.focusable = true;
    this.hoverable = true;
    this.stretch = true;
    if (options.flex) this.flexGrow = options.flex === true ? 1 : options.flex;
    var saved = ComponentStateRegistry.restoreState("field:" + this.id);
    var len = String(binding.value || "").length;
    this.cursor = saved ? Math.min(saved.cursor, len) : len;
    this.scrollX = saved ? saved.scrollX : 0;
    if (options.autofocus && UIApp.current && UIApp.current.focusId === null) UIApp.current.focusId = this.id;
  }

  text() { return String(this.binding.value || ""); }
  shown() { var t = this.text(); return this.secure ? "*".repeat(t.length) : t; }
  save() { ComponentStateRegistry.saveState("field:" + this.id, { cursor: this.cursor, scrollX: this.scrollX }); }
  focused() { return UIApp.current && UIApp.current.focusId === this.id; }

  measure(maxW, maxH) {
    var lineH = measureText("Xg", this.size, this.font).height;
    this.width = isFinite(maxW) ? maxW : 240;
    this.height = lineH + this.padY * 2;
  }

  render() {
    var focused = this.focused();
    D.fillRoundRect(this.x, this.y, this.width, this.height, Theme.radius, Theme.background);
    D.drawRoundRect(this.x, this.y, this.width, this.height, Theme.radius, focused ? Theme.accent : Theme.border, focused ? 1.5 : 1);
    var shown = this.shown();
    var innerW = this.width - this.padX * 2;
    var caretX = measureText(shown.slice(0, this.cursor), this.size, this.font).width;
    // Keep the caret in view
    if (caretX - this.scrollX > innerW - 2) this.scrollX = caretX - innerW + 2;
    if (caretX - this.scrollX < 0) this.scrollX = caretX;
    if (measureText(shown, this.size, this.font).width <= innerW) this.scrollX = 0;
    D.pushClip(this.x + this.padX - 1, this.y, innerW + 2, this.height);
    var tx = this.x + this.padX - this.scrollX, ty = this.y + this.padY;
    if (shown.length === 0) D.drawText(tx, ty, this.placeholder, Theme.dim, this.size, undefined, this.font);
    else D.drawText(tx, ty, shown, Theme.text, this.size, undefined, this.font);
    if (focused && UIApp.current.caretOn) {
      D.fillRect(Math.round(tx + caretX), this.y + this.padY, 1.5, this.height - this.padY * 2, Theme.accent);
    }
    D.popClip();
  }

  // Place the caret at the character boundary nearest the click
  handleTouch(x, y) {
    var shown = this.shown();
    var target = x - (this.x + this.padX - this.scrollX);
    var best = 0, bestDist = Infinity;
    for (var i = 0; i <= shown.length; i++) {
      var d = Math.abs(measureText(shown.slice(0, i), this.size, this.font).width - target);
      if (d < bestDist) { bestDist = d; best = i; }
    }
    this.cursor = best;
    this.save();
    return true;
  }
  release() {}

  setText(t, cursor) {
    this.cursor = cursor;
    this.save();
    this.binding.value = t;
  }

  handleKey(name, mods, text) {
    var t = this.text(), c = this.cursor;
    var ctrl = (mods & 2) !== 0;
    if (ctrl) {
      if (name === "a") { this.cursor = 0; }
      else if (name === "e") { this.cursor = t.length; }
      else if (name === "u") { this.setText(t.slice(c), 0); }
      else if (name === "k") { this.setText(t.slice(0, c), c); }
      else if (name === "w") {
        var i = c;
        while (i > 0 && t[i - 1] === " ") i--;
        while (i > 0 && t[i - 1] !== " ") i--;
        this.setText(t.slice(0, i) + t.slice(c), i);
      }
      else return false;
      this.save();
      return true;
    }
    if (name === "BackSpace") { if (c > 0) this.setText(t.slice(0, c - 1) + t.slice(c), c - 1); }
    else if (name === "Delete") { if (c < t.length) this.setText(t.slice(0, c) + t.slice(c + 1), c); }
    else if (name === "Left") { this.cursor = Math.max(0, c - 1); }
    else if (name === "Right") { this.cursor = Math.min(t.length, c + 1); }
    else if (name === "Home") { this.cursor = 0; }
    else if (name === "End") { this.cursor = t.length; }
    else if (name === "Return" || name === "KP_Enter") { if (this.onSubmit) this.onSubmit(t); }
    else if (text) { this.setText(t.slice(0, c) + text + t.slice(c), c + text.length); }
    else return false;
    this.save();
    return true;
  }
}

// ===== TOGGLE =====

// new Toggle(observable-bool, { onChange })
class Toggle extends Component {
  constructor(binding, options = {}) {
    super();
    this.binding = binding;
    this.onChange = options.onChange || null;
    this.interactive = true;
    this.hoverable = true;
  }
  measure() { this.width = 40; this.height = 22; }
  render() {
    var on = !!this.binding.value;
    D.fillRoundRect(this.x, this.y, 40, 22, 11, on ? Theme.good : Theme.hover);
    D.fillCircle(this.x + (on ? 29 : 11), this.y + 11, 8, "#FFFFFF");
  }
  handleTouch() { return true; }
  release(x, y) {
    if (!this.hitTest(x, y)) return;
    this.binding.value = !this.binding.value;
    if (this.onChange) this.onChange(this.binding.value);
  }
}

// ===== PROGRESS / IMAGE / CANVAS =====

// new ProgressBar(0..1 | () => 0..1, { color, height })
class ProgressBar extends Component {
  constructor(value, options = {}) {
    super();
    this.getValue = typeof value === "function" ? value : () => value;
    this.color = options.color || Theme.accent;
    this.barHeight = options.height || 6;
    this.stretch = true;
  }
  measure(maxW) { this.width = isFinite(maxW) ? maxW : 160; this.height = this.barHeight; }
  render() {
    var f = Math.max(0, Math.min(1, this.getValue() || 0));
    D.fillRoundRect(this.x, this.y, this.width, this.height, this.height / 2, Theme.track);
    if (f > 0) D.fillRoundRect(this.x, this.y, Math.max(this.height, this.width * f), this.height, this.height / 2, resolve(this.color));
  }
}

// new Image("/path/to.png", { width, height, fallback: "A" })
// When the file is missing or is not a PNG, the fallback letter is drawn on a tile.
class Image extends Component {
  constructor(path, options = {}) {
    super();
    this.path = path;
    this.w = options.width || 32;
    this.h = options.height || this.w;
    this.fallback = options.fallback || "";
    this.tint = options.tint || Theme.accent;
  }
  measure() { this.width = this.w; this.height = this.h; }
  render() {
    if (this.path && D.drawImage(this.path, this.x, this.y, this.w, this.h)) return;
    D.fillRoundRect(this.x, this.y, this.w, this.h, Math.round(this.w * 0.24), mixColor(this.tint, Theme.background, 0.72));
    if (this.fallback) {
      var size = Math.round(this.h * 0.5);
      var m = measureText(this.fallback, size, Theme.bold);
      D.drawText(Math.round(this.x + (this.w - m.width) / 2), Math.round(this.y + (this.h - m.height) / 2), this.fallback, this.tint, size, undefined, Theme.bold);
    }
  }
}

// Free drawing inside a layout: new Canvas((x, y, w, h) => { ... }, { width, height })
class Canvas extends Component {
  constructor(draw, options = {}) {
    super();
    this.draw = draw;
    if (options.width !== undefined) this.fixedWidth = options.width;
    if (options.height !== undefined) this.fixedHeight = options.height;
    if (options.flex) this.flexGrow = options.flex === true ? 1 : options.flex;
    if (options.onTap) { this.tap = options.onTap; this.interactive = true; }
  }
  measure(maxW, maxH) {
    this.width = isFinite(maxW) ? maxW : 0;
    this.height = isFinite(maxH) ? maxH : 0;
  }
  render() { this.draw(this.x, this.y, this.width, this.height); }
  handleTouch() { return true; }
  release(x, y) { if (this.tap && this.hitTest(x, y)) this.tap(x - this.x, y - this.y); }
}

// ===== UI APP =====

// new UIApp(buildUI, { window: { kind, title, width, height, ... }, backgroundColor, onKey, onClose })
// window.kind: "window" (default), "panel" (docked to an edge), "overlay", "background"
class UIApp {
  constructor(buildUIFunc, options = {}) {
    this.buildUI = buildUIFunc;
    this.ui = null;
    this.forceRebuild = true;
    this.needsLayout = true;
    this.needsRender = true;
    // A colour, or a function returning one so it follows the theme; the default always does
    this.backgroundColor = options.backgroundColor || function () { return Theme.background; };
    this.onKey = options.onKey || null;
    this.onClose = options.onClose || null;
    this.focusId = null;
    this.captured = null;
    this.hovered = null;
    this.pointerX = -1;
    this.pointerY = -1;
    this.caretOn = true;
    this.caretTimer = null;
    UIApp.current = this;
    if (options.window) Rocket.window.configure(options.window);
    this.schedule();
  }

  // Ids for components that keep state but were not given one: stable as
  // long as the build function creates them in the same order
  static autoId(kind) {
    UIApp._ids[kind] = (UIApp._ids[kind] || 0) + 1;
    return kind + "#" + UIApp._ids[kind];
  }

  schedule() { Rocket.window.requestFrame(); }

  rebuildUI() { this.forceRebuild = true; this.schedule(); }
  setNeedsLayout() { this.needsLayout = true; this.schedule(); }
  setNeedsRender() { this.needsRender = true; this.schedule(); }
  setNeedsRedraw() { this.setNeedsRender(); }

  focus(id) {
    if (this.focusId === id) return;
    this.focusId = id;
    this.caretOn = true;
    this.updateCaretTimer();
    this.setNeedsRender();
  }

  updateCaretTimer() {
    var self = this;
    if (this.focusId !== null && this.caretTimer === null) {
      this.caretTimer = setInterval(function () { self.caretOn = !self.caretOn; self.setNeedsRender(); }, 530);
    } else if (this.focusId === null && this.caretTimer !== null) {
      clearInterval(this.caretTimer);
      this.caretTimer = null;
    }
  }

  focusedComponent() {
    var id = this.focusId, found = null;
    if (id === null || !this.ui) return null;
    this.ui.walk(function (c) { if (c.focusable && c.id === id) found = c; });
    return found;
  }

  frame() {
    var w = Rocket.window.width, h = Rocket.window.height;
    if (this.forceRebuild || !this.ui) {
      UIApp._ids = {};
      this.ui = this.buildUI();
      this.forceRebuild = false;
      this.needsLayout = true;
      this.recapture = this.captured;
      this.captured = null;
      this.updateCaretTimer();
    }
    if (this.needsLayout) {
      Component.sizeChild(this.ui, w, h);
      this.ui.place(0, 0, w, h);
      this.needsLayout = false;
      this.needsRender = true;
      // A rebuild while a button is held (state changed under the pointer)
      // must not lose the click: the press carries over to the new component
      // of the same kind at the press point
      if (this.recapture) {
        var old = this.recapture, hits = [];
        this.recapture = null;
        this.ui.collectAt(this.pressX, this.pressY, hits);
        for (var i = hits.length - 1; i >= 0; i--) {
          if (hits[i].interactive && hits[i].constructor === old.constructor) {
            this.captured = hits[i];
            if ("pressed" in hits[i]) hits[i].pressed = true;
            break;
          }
        }
      }
      this.updateHover();
    }
    if (this.needsRender) {
      D.clearScreen(resolve(this.backgroundColor));
      this.ui.render();
      D.refreshDisplay();
      this.needsRender = false;
    }
  }

  updateHover() {
    var hits = [];
    if (this.ui && this.pointerX >= 0) this.ui.collectAt(this.pointerX, this.pointerY, hits);
    var next = null;
    for (var i = hits.length - 1; i >= 0; i--) if (hits[i].hoverable) { next = hits[i]; break; }
    if (next === this.hovered) return;
    if (this.hovered) this.hovered.hovered = false;
    if (next) next.hovered = true;
    this.hovered = next;
    this.needsRender = true;
    this.schedule();
  }

  onPointer(phase, x, y) {
    if (!this.ui) return;
    this.pointerX = x;
    this.pointerY = y;
    if (phase === 0) {
      this.pressX = x;
      this.pressY = y;
      var hits = [];
      this.ui.collectAt(x, y, hits);
      var target = null;
      for (var i = hits.length - 1; i >= 0; i--) {
        if (hits[i].interactive && hits[i].handleTouch(x, y)) { target = hits[i]; break; }
      }
      this.captured = target;
      this.focus(target && target.focusable ? target.id : null);
      this.setNeedsRender();
    } else if (phase === 1) {
      if (this.captured && this.captured.updateTouch) { this.captured.updateTouch(x, y); this.setNeedsRender(); }
      else this.updateHover();
    } else {
      var c = this.captured;
      this.captured = null;
      if (c) { c.release(x, y); this.setNeedsRender(); }
      this.updateHover();
    }
  }

  onLeave() {
    this.pointerX = -1;
    this.pointerY = -1;
    this.updateHover();
  }

  onScroll(x, y, dx, dy) {
    if (!this.ui) return;
    var hits = [];
    this.ui.collectAt(x, y, hits);
    for (var i = hits.length - 1; i >= 0; i--) {
      if (hits[i].handleScroll && hits[i].handleScroll(x, y, dx, dy)) return;
    }
  }

  onKeyEvent(pressed, name, mods, text) {
    if (!pressed) return;
    this.caretOn = true;
    if (name === "Tab") { this.cycleFocus((mods & 1) ? -1 : 1); return; }
    var f = this.focusedComponent();
    if (f && f.handleKey(name, mods, text)) { this.setNeedsRender(); return; }
    if (this.onKey) this.onKey(name, mods, text);
  }

  cycleFocus(dir) {
    var list = [];
    if (this.ui) this.ui.walk(function (c) { if (c.focusable) list.push(c.id); });
    if (!list.length) return;
    var i = list.indexOf(this.focusId);
    this.focus(list[(i + dir + list.length) % list.length]);
  }
}
UIApp._ids = {};
UIApp.current = null;

// The host delivers everything through this one function
function __rocketEvent(type, a, b, c, d) {
  var app = UIApp.current;
  if (!app) return;
  if (type === "frame") app.frame();
  else if (type === "pointer") app.onPointer(a, b, c);
  else if (type === "leave") app.onLeave();
  else if (type === "scroll") app.onScroll(a, b, c, d);
  else if (type === "key") app.onKeyEvent(a, b, c, d);
  else if (type === "resize") app.setNeedsLayout();
  else if (type === "close") { if (!app.onClose || app.onClose() !== false) Rocket.window.close(); }
  else if (app.onEvent) app.onEvent(type, a, b, c, d);
}

Rocket.system.logInfo("UI Framework loaded");
