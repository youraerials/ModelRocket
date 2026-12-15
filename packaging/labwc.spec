# labwc for ModelRocket. EPEL 10 ships wlroots 0.18 but not labwc; the 0.8
# series is the one that builds against it.
%global debug_package %{nil}

Name:           labwc
Version:        0.8.4
Release:        1%{?dist}
Summary:        Wayland window-stacking compositor
License:        GPL-2.0-only
URL:            https://github.com/labwc/labwc
Source0:        https://github.com/labwc/labwc/archive/refs/tags/%{version}.tar.gz#/labwc-%{version}.tar.gz

BuildRequires:  gcc meson ninja-build pkgconf-pkg-config
BuildRequires:  wlroots-devel wayland-devel wayland-protocols-devel
BuildRequires:  libxkbcommon-devel libinput-devel libxml2-devel glib2-devel
BuildRequires:  cairo-devel pango-devel libpng-devel libdrm-devel pixman-devel
BuildRequires:  libxcb-devel xcb-util-wm-devel
Requires:       xorg-x11-server-Xwayland

%description
labwc is a wlroots-based stacking compositor. ModelRocket uses it only to
place and decorate windows; the panel, launcher and wallpaper are separate
programs.

%prep
%autosetup -n labwc-%{version}

%build
meson setup build --prefix=%{_prefix} --buildtype=release --wrap-mode=nodownload \
  -Dman-pages=disabled -Dnls=disabled -Dicon=disabled -Dsvg=disabled -Dxwayland=enabled
ninja -C build %{?_smp_mflags}

%install
DESTDIR=%{buildroot} ninja -C build install

%files
%license LICENSE
%{_bindir}/labwc
%{_datadir}/doc/labwc
%{_datadir}/wayland-sessions/labwc.desktop
%{_datadir}/xdg-desktop-portal/labwc-portals.conf
%{_datadir}/icons/hicolor/scalable/apps/labwc*.svg
