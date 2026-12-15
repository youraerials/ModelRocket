# wlr-randr for ModelRocket: sets a display's scale (and mode) on wlroots
# compositors. labwc has no display settings of its own, and EPEL 10 does not
# ship this tool. rocket-display uses it.
%global debug_package %{nil}

Name:           wlr-randr
Version:        0.5.0
Release:        1%{?dist}
Summary:        Display configuration tool for wlroots compositors
License:        MIT
URL:            https://gitlab.freedesktop.org/emersion/wlr-randr
Source0:        %{url}/-/archive/v%{version}/wlr-randr-v%{version}.tar.gz

BuildRequires:  gcc meson ninja-build pkgconf-pkg-config wayland-devel

%description
wlr-randr lists the displays of a wlroots-based Wayland compositor and changes
their mode, position and scale.

%prep
%autosetup -n wlr-randr-v%{version}

%build
meson setup build --prefix=%{_prefix} --buildtype=release --wrap-mode=nodownload
ninja -C build %{?_smp_mflags}

%install
DESTDIR=%{buildroot} ninja -C build install
# The manual page is only built where scdoc is installed; leave it out either way
rm -rf %{buildroot}%{_mandir}

%files
%license LICENSE
%{_bindir}/wlr-randr
