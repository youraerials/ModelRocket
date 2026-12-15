# ModelRocket: the app host, UI framework, shell and apps, and the system
# files that make a Rocky Linux install boot into them.
# Built by os/build-iso.sh, which passes mr_version from the VERSION file.
%global debug_package %{nil}

Name:           modelrocket
Version:        %{mr_version}
Release:        1%{?dist}
Summary:        Minimal JavaScript desktop with local models in containers
# The bundled QuickJS-ng (runtime/vendor/quickjs) is MIT as well; its licence
# file is installed beside the project's.
License:        MIT
Source0:        modelrocket-%{version}.tar.gz

BuildRequires:  gcc make pkgconf-pkg-config
BuildRequires:  wayland-devel wayland-protocols-devel libxkbcommon-devel cairo-devel pango-devel
# %check draws text; a bare build container has no fonts otherwise
BuildRequires:  default-fonts-core-sans

# The compositor and what it needs to put pixels on screen
Requires:       labwc wlr-randr foot wlroots mesa-dri-drivers adwaita-cursor-theme xkeyboard-config
Requires:       google-noto-sans-vf-fonts google-noto-sans-mono-vf-fonts default-fonts-core-sans default-fonts-core-mono
# Containers, apps, and the tools the scripts and services.js call
Requires:       podman flatpak curl jq util-linux procps-ng polkit dbus-daemon
# Wi-Fi setup in the Welcome app, and the PCI id list it names the graphics hardware from
Requires:       NetworkManager NetworkManager-wifi hwdata

%description
rocketjs runs JavaScript apps written with the Rocket UI framework (a port of
Oriel's declarative framework) on Wayland. This package also carries the
session that starts the compositor at boot, the panel, launcher and apps, the
theme tools, and the container unit for the local Gemma model.

%prep
%autosetup -n modelrocket-%{version}

%build
# Two files named LICENSE cannot be installed side by side
cp runtime/vendor/quickjs/LICENSE runtime/vendor/quickjs/LICENSE.quickjs
make -C runtime %{?_smp_mflags}

%install
make -C runtime install DESTDIR=%{buildroot} PREFIX=%{_prefix}
cp -a os/rootfs/. %{buildroot}/
chmod 755 %{buildroot}%{_libexecdir}/rocket-session %{buildroot}%{_bindir}/rocket*

%check
# The framework and an app load and draw a frame without a display
ROCKET_LIB=%{buildroot}%{_datadir}/rocket/lib %{buildroot}%{_bindir}/rocketjs \
  --headless 320x200 --duration 100 %{buildroot}%{_datadir}/rocket/apps/demo.js

%post
# Window decorations are generated from the theme file
%{_bindir}/rocket-theme apply --system >/dev/null 2>&1 || :

%files
%license LICENSE
%license runtime/vendor/quickjs/LICENSE.quickjs
%{_bindir}/rocketjs
%{_bindir}/rocket
%{_bindir}/rocket-launcher
%{_bindir}/rocket-llm
%{_bindir}/rocket-theme
%{_bindir}/rocket-display
%{_libexecdir}/rocket-session
%{_datadir}/rocket
%dir %{_sysconfdir}/rocket
%config(noreplace) %{_sysconfdir}/rocket/theme.json
%dir %{_sysconfdir}/xdg/labwc
%config(noreplace) %{_sysconfdir}/xdg/labwc/rc.xml
%config(noreplace) %{_sysconfdir}/xdg/labwc/autostart
%config(noreplace) %{_sysconfdir}/xdg/labwc/environment
%{_sysconfdir}/systemd/system/rocket-session.service
%{_sysconfdir}/containers/systemd/users/rocket-llm.container
%ghost %{_datadir}/themes/Rocket
%ghost %{_sysconfdir}/xdg/foot
