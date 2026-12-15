#!/bin/bash
# Turn a base Rocky Linux install into ModelRocket. Run as root in the guest,
# from the source tree (vm/vm.sh provision does this). Safe to rerun: each
# stage checks what is already there.
#
#   provision.sh            everything below
#   provision.sh packages   repositories and packages
#   provision.sh labwc      build and install the compositor
#   provision.sh runtime    build and install rocketjs, the framework and apps
#   provision.sh system     session, compositor config, flatpak remote, pods
set -euo pipefail

SRC="$(cd "$(dirname "$0")/.." && pwd)"
USER_NAME="${ROCKET_USER:-rocket}"
LABWC_VERSION=0.8.4
RANDR_VERSION=0.5.0
FOOT_VERSION=1.28.0
STAGE="${1:-all}"

log() { echo "== $*"; }
want() { [ "$STAGE" = all ] || [ "$STAGE" = "$1" ]; }
as_user() { sudo -u "$USER_NAME" XDG_RUNTIME_DIR="/run/user/$(id -u "$USER_NAME")" "$@"; }

stage_packages() {
  log "repositories"
  rpm -q epel-release >/dev/null 2>&1 || dnf -y install epel-release
  /usr/bin/crb enable >/dev/null

  log "runtime packages"
  dnf -y install \
    wlroots xorg-x11-server-Xwayland mesa-dri-drivers \
    cairo pango libxkbcommon libwayland-client \
    adwaita-cursor-theme xkeyboard-config \
    podman flatpak curl jq \
    dbus-daemon polkit
  # Fonts: names differ between point releases, so take what exists
  dnf -y install --setopt=strict=0 \
    google-noto-sans-vf-fonts google-noto-sans-mono-vf-fonts google-noto-color-emoji-fonts \
    default-fonts-core-sans default-fonts-core-mono

  log "build packages"
  dnf -y install \
    gcc make git meson ninja-build pkgconf-pkg-config \
    wayland-devel wayland-protocols-devel libxkbcommon-devel \
    cairo-devel pango-devel glib2-devel libpng-devel \
    wlroots-devel libinput-devel libxml2-devel libdrm-devel pixman-devel \
    libxcb-devel xcb-util-wm-devel
}

stage_labwc() {
  if [ -x /usr/bin/labwc ] && /usr/bin/labwc --version 2>/dev/null | grep -q "$LABWC_VERSION"; then
    log "labwc $LABWC_VERSION already installed"
    return
  fi
  log "building labwc $LABWC_VERSION"
  local work=/var/tmp/labwc-build
  rm -rf "$work"
  git clone -q --depth 1 --branch "$LABWC_VERSION" https://github.com/labwc/labwc "$work"
  # --wrap-mode=nodownload: build only against system packages; optional
  # features whose libraries are missing (icons, SVG buttons) are left out
  meson setup "$work/build" "$work" --prefix=/usr --buildtype=release --wrap-mode=nodownload \
    -Dman-pages=disabled -Dnls=disabled -Dicon=disabled -Dsvg=disabled -Dxwayland=enabled
  ninja -C "$work/build"
  ninja -C "$work/build" install
  rm -rf "$work"
}

# wlr-randr sets display scale; not packaged in EPEL 10
stage_randr() {
  if [ -x /usr/bin/wlr-randr ]; then return; fi
  log "building wlr-randr $RANDR_VERSION"
  local work=/var/tmp/wlr-randr-build
  rm -rf "$work"
  git clone -q --depth 1 --branch "v$RANDR_VERSION" https://gitlab.freedesktop.org/emersion/wlr-randr.git "$work"
  meson setup "$work/build" "$work" --prefix=/usr --buildtype=release --wrap-mode=nodownload
  ninja -C "$work/build" install
  rm -rf "$work"
}

# foot, the terminal; not packaged in EPEL 10. Its two libraries are built in.
stage_foot() {
  if [ -x /usr/bin/foot ]; then return; fi
  log "building foot $FOOT_VERSION"
  dnf -y -q install pixman-devel fontconfig-devel freetype-devel harfbuzz-devel utf8proc-devel
  local work=/var/tmp/foot-build
  rm -rf "$work"
  git clone -q --depth 1 --branch "$FOOT_VERSION" https://codeberg.org/dnkl/foot.git "$work"
  git clone -q --depth 1 --branch 3.3.3 https://codeberg.org/dnkl/fcft.git "$work/subprojects/fcft"
  git clone -q --depth 1 --branch 1.1.0 https://codeberg.org/dnkl/tllist.git "$work/subprojects/tllist"
  meson setup "$work/build" "$work" --prefix=/usr --sysconfdir=/etc --buildtype=release \
    --wrap-mode=nodownload --default-library=static -Ddocs=disabled -Dterminfo=disabled -Dfcft:docs=disabled
  ninja -C "$work/build" install
  rm -rf "$work" /etc/xdg/foot/foot.ini
}

stage_runtime() {
  log "building rocketjs"
  make -C "$SRC/runtime" -j"$(nproc)"
  make -C "$SRC/runtime" install PREFIX=/usr
  rocketjs --lib /usr/share/rocket/lib --headless 320x200 --duration 100 /usr/share/rocket/apps/demo.js
}

stage_system() {
  log "system files"
  cp -r "$SRC/os/rootfs/." /
  chmod 755 /usr/libexec/rocket-session /usr/bin/rocket /usr/bin/rocket-launcher /usr/bin/rocket-llm /usr/bin/rocket-theme /usr/bin/rocket-display
  rocket-theme apply --system
  restorecon -R /etc/xdg/labwc /etc/systemd/system/rocket-session.service /usr/libexec/rocket-session \
    /usr/bin/rocket /usr/bin/rocket-launcher /usr/bin/rocket-llm /usr/share/themes/Rocket /usr/share/rocket \
    /etc/containers/systemd 2>/dev/null || true

  log "session"
  systemctl daemon-reload
  systemctl disable getty@tty1.service >/dev/null 2>&1 || true
  systemctl enable rocket-session.service
  systemctl set-default graphical.target >/dev/null

  log "rootless containers for $USER_NAME"
  loginctl enable-linger "$USER_NAME"
  grep -q "^$USER_NAME:" /etc/subuid || usermod --add-subuids 100000-165535 --add-subgids 100000-165535 "$USER_NAME"

  log "flathub (per-user, no root needed to install apps)"
  as_user flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo || \
    echo "   could not reach flathub; rerun 'provision.sh system' when online"
}

if want packages; then stage_packages; fi
if want labwc; then stage_labwc; stage_randr; stage_foot; fi
if want runtime; then stage_runtime; fi
if want system; then stage_system; fi
log "done ($STAGE). Reboot, or: systemctl restart rocket-session"
