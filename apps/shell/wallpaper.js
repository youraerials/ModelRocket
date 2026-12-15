// The desktop background: a layer-shell surface behind every window.

function buildUI() {
  return new Canvas(function (x, y, w, h) {
    // A soft glow low on the screen, drawn as translucent circles
    var cx = w * 0.5, cy = h * 1.15;
    for (var i = 12; i >= 1; i--) {
      Rocket.display.fillCircle(cx, cy, h * 0.085 * i, Theme.wallpaperGlow, 5);
    }
    var label = "ModelRocket";
    var m = measureText(label, 13, Theme.font);
    Rocket.display.drawText(Math.round(w - m.width - 18), Math.round(h - m.height - 14), label, Theme.dim, 13, undefined, Theme.font);
  }, { flex: true });
}

new UIApp(buildUI, {
  backgroundColor: function () { return Theme.wallpaper; },
  window: { kind: "background", appId: "rocket.wallpaper" },
});
