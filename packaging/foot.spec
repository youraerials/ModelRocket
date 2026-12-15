# foot for ModelRocket: a small, fast Wayland terminal. EPEL 10 does not ship
# it, nor the two libraries it needs from the same author (fcft for fonts,
# tllist, a header). Those are built in as static subprojects, so this is one
# self-contained package.
%global debug_package %{nil}
%global fcft_version 3.3.3
%global tllist_version 1.1.0

Name:           foot
Version:        1.28.0
Release:        1%{?dist}
Summary:        Fast, lightweight Wayland terminal emulator
License:        MIT
URL:            https://codeberg.org/dnkl/foot
Source0:        %{url}/archive/%{version}.tar.gz#/foot-%{version}.tar.gz
Source1:        https://codeberg.org/dnkl/fcft/archive/%{fcft_version}.tar.gz#/fcft-%{fcft_version}.tar.gz
Source2:        https://codeberg.org/dnkl/tllist/archive/%{tllist_version}.tar.gz#/tllist-%{tllist_version}.tar.gz

BuildRequires:  gcc meson ninja-build pkgconf-pkg-config
BuildRequires:  wayland-devel wayland-protocols-devel libxkbcommon-devel
BuildRequires:  pixman-devel fontconfig-devel freetype-devel harfbuzz-devel utf8proc-devel
# The "foot" terminal description that programs look up is in ncurses-base
Requires:       ncurses-base

%description
foot is a Wayland-native terminal emulator. ModelRocket generates its colours
from the system theme (see rocket-theme).

%prep
%setup -q -n foot
mkdir -p subprojects
tar -xf %{SOURCE1} -C subprojects
tar -xf %{SOURCE2} -C subprojects

%build
meson setup build --prefix=%{_prefix} --sysconfdir=%{_sysconfdir} --buildtype=release \
  --wrap-mode=nodownload --default-library=static \
  -Ddocs=disabled -Dterminfo=disabled -Dfcft:docs=disabled
ninja -C build %{?_smp_mflags}

%install
DESTDIR=%{buildroot} ninja -C build install
# Only the terminal is wanted: not the bundled libraries' development files,
# and not a default configuration (modelrocket writes one from the theme)
rm -rf %{buildroot}%{_includedir} %{buildroot}%{_libdir}/pkgconfig %{buildroot}%{_libdir}/*.a \
       %{buildroot}%{_sysconfdir}/xdg/foot %{buildroot}%{_datadir}/doc
(cd %{buildroot} && find . \( -type f -o -type l \) | sed 's|^\.||') > files.list

%files -f files.list
%license LICENSE
