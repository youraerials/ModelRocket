#!/bin/bash
# Build the ModelRocket installer ISO.
#
#   build-iso.sh ROCKY-MINIMAL.iso OUT.iso [--unattended DISK] [--ssh-key FILE.pub]
#
# Run as root on Rocky Linux 10 of the architecture you are building for
# (the Makefile's "make iso" does this inside the dev VM). Steps:
#   1. build RPMs for labwc, wlr-randr, foot and modelrocket from this tree
#   2. resolve the complete install (packaging/installer-packages.txt) and
#      download every package in it into a repository
#   3. put the kickstart on the Rocky minimal ISO and replace its package
#      repository with that one
# The result installs with no network and, like the Rocky ISO it is made
# from, can be written straight to a USB stick.
#
# By default the installer asks which disk to use and nothing else.
# --unattended DISK (for example vda or nvme0n1) answers that too: the disk is
# ERASED without asking. Use it for automated tests, not for an ISO you hand out.
set -euo pipefail

[ $# -ge 2 ] || { sed -n '2,19p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
IN="$(readlink -f "$1")"; OUT="$(readlink -f "$2")"; shift 2
STORAGE=""; SSHKEY=""
while [ $# -gt 0 ]; do
  case "$1" in
    --unattended)
      disk="${2:?--unattended needs a disk name}"
      STORAGE="zerombr\nclearpart --all --initlabel --drives=$disk\nignoredisk --only-use=$disk\nautopart --type=plain --fstype=xfs --nohome"
      shift 2 ;;
    --ssh-key)
      SSHKEY="sshkey --username=rocket \"$(cat "${2:?--ssh-key needs a file}")\""
      shift 2 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
done

SRC="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="$(cat "$SRC/VERSION")"
ARCH="$(uname -m)"
WORK="${ROCKET_BUILD_DIR:-/var/tmp/modelrocket-build}"
TOP="$WORK/rpmbuild"
REPO="$WORK/modelrocket-repo"
LOCAL="$WORK/local-rpms"     # the RPMs built here; dnf copies them into REPO with everything else
log() { echo "== $*"; }

# The Rocky minimal ISO holds one package repository, in a directory named
# after its variant ("Minimal")
VARIANT="$(bsdtar -xOf "$IN" .treeinfo 2>/dev/null | awk -F' *= *' '/^variants/ { print $2; exit }' || true)"
VARIANT="${VARIANT:-Minimal}"

log "build tools"
rpm -q epel-release >/dev/null 2>&1 || dnf -y -q install epel-release
/usr/bin/crb enable >/dev/null
dnf -y -q install rpm-build createrepo_c lorax xorriso isomd5sum dnf-plugins-core rsync tar curl xz zstd

rm -rf "$TOP" "$REPO" "$LOCAL"
mkdir -p "$TOP"/{SOURCES,SPECS} "$REPO/Packages" "$LOCAL" "$WORK/cache"

log "sources"
labwc_version="$(awk '/^Version:/ { print $2 }' "$SRC/packaging/labwc.spec")"
labwc_tar="$WORK/cache/labwc-$labwc_version.tar.gz"
[ -s "$labwc_tar" ] || curl -sSL --fail -o "$labwc_tar" "https://github.com/labwc/labwc/archive/refs/tags/$labwc_version.tar.gz"
cp "$labwc_tar" "$TOP/SOURCES/"
randr_version="$(awk '/^Version:/ { print $2 }' "$SRC/packaging/wlr-randr.spec")"
randr_tar="$WORK/cache/wlr-randr-v$randr_version.tar.gz"
[ -s "$randr_tar" ] || curl -sSL --fail -o "$randr_tar" "https://gitlab.freedesktop.org/emersion/wlr-randr/-/archive/v$randr_version/wlr-randr-v$randr_version.tar.gz"
cp "$randr_tar" "$TOP/SOURCES/"
# foot and the two libraries built into it; file names and versions as in its spec
foot_version="$(awk '/^Version:/ { print $2 }' "$SRC/packaging/foot.spec")"
fcft_version="$(awk '/^%global fcft_version/ { print $3 }' "$SRC/packaging/foot.spec")"
tllist_version="$(awk '/^%global tllist_version/ { print $3 }' "$SRC/packaging/foot.spec")"
for item in "foot $foot_version" "fcft $fcft_version" "tllist $tllist_version"; do
  set -- $item
  tarball="$WORK/cache/$1-$2.tar.gz"
  [ -s "$tarball" ] || curl -sSL --fail -o "$tarball" "https://codeberg.org/dnkl/$1/archive/$2.tar.gz"
  cp "$tarball" "$TOP/SOURCES/"
done
# The tarball is this tree, without build output and without the VM's files
tar -C "$SRC" --transform "s,^\.,modelrocket-$VERSION," \
  --exclude=./.git --exclude=./vm --exclude=./dist --exclude=./runtime/build \
  -czf "$TOP/SOURCES/modelrocket-$VERSION.tar.gz" .

log "build dependencies"
dnf -y -q builddep "$SRC/packaging/labwc.spec" --define "mr_version $VERSION"
dnf -y -q builddep "$SRC/packaging/wlr-randr.spec" --define "mr_version $VERSION"
dnf -y -q builddep "$SRC/packaging/foot.spec" --define "mr_version $VERSION"
dnf -y -q builddep "$SRC/packaging/modelrocket.spec" --define "mr_version $VERSION"

log "rpm: labwc $labwc_version"
rpmbuild -bb --quiet --define "_topdir $TOP" "$SRC/packaging/labwc.spec"
log "rpm: wlr-randr $randr_version"
rpmbuild -bb --quiet --define "_topdir $TOP" "$SRC/packaging/wlr-randr.spec"
log "rpm: foot $foot_version"
rpmbuild -bb --quiet --define "_topdir $TOP" "$SRC/packaging/foot.spec"
log "rpm: modelrocket $VERSION"
rpmbuild -bb --quiet --define "_topdir $TOP" --define "mr_version $VERSION" "$SRC/packaging/modelrocket.spec"
cp "$TOP"/RPMS/*/*.rpm "$LOCAL/"

log "packages for the ISO"
# The whole install is resolved here as one transaction into an empty root,
# exactly as the installer will do it, and every package in the result is
# downloaded. That makes the repository complete and consistent by itself:
# a partial set of newer packages would conflict with the older ones on the
# Rocky media and stop the installer.
createrepo_c -q "$LOCAL"
# Our own RPMs change on every build; metadata cached for them from an earlier run would not match
rm -rf "$WORK"/cache/dnf/mrlocal-*
mapfile -t WANT < <(awk -v arch="$ARCH" '
  /^[[:space:]]*(#|$)/ { next }
  /\[[a-z0-9_]+\]$/ { if ($NF != "[" arch "]") next; $NF = "" }
  { gsub(/[[:space:]]+$/, ""); print }' "$SRC/packaging/installer-packages.txt")
dnf -y -q install --downloadonly --destdir "$REPO/Packages" \
  --installroot "$WORK/emptyroot" --releasever "$(rpm -E %rhel)" \
  --setopt=reposdir=/etc/yum.repos.d --setopt=varsdir=/etc/dnf/vars --setopt=cachedir="$WORK/cache/dnf" \
  --repofrompath "mrlocal,file://$LOCAL" --setopt=mrlocal.gpgcheck=0 --setopt=mrlocal.metadata_expire=0 \
  "${WANT[@]}"
# Packages from a local repository are used in place rather than downloaded
cp -n "$LOCAL"/*.rpm "$REPO/Packages/"

# The installer also asks for packages nobody lists, depending on the machine
# (boot loader pieces for the firmware, drivers, firmware files). Whatever the
# Rocky media carried, this repository carries too, at the current version.
xorriso -indev "$IN" -find "/$VARIANT" -name '*.rpm' -exec lsdl -- 2>/dev/null \
  | sed -n "s|.*/\\([^/]*\\)\\.rpm'*\$|\\1|p" \
  | sed -E 's/-[^-]+-[^-]+\.[^.]+$//' | sort -u > "$WORK/media-names.txt"
[ "$(wc -l < "$WORK/media-names.txt")" -gt 100 ] || { echo "could not list the packages on $IN" >&2; exit 1; }
have="$(ls "$REPO/Packages" | sed -E 's/-[^-]+-[^-]+\.[^.]+\.rpm$//' | sort -u)"
mapfile -t EXTRA < <(comm -23 "$WORK/media-names.txt" <(echo "$have"))
if [ "${#EXTRA[@]}" -gt 0 ]; then
  # A name that has since left the repositories is reported and skipped
  dnf -y -q download --resolve --destdir "$REPO/Packages" \
    --installroot "$WORK/emptyroot" --releasever "$(rpm -E %rhel)" \
    --setopt=reposdir=/etc/yum.repos.d --setopt=varsdir=/etc/dnf/vars --setopt=cachedir="$WORK/cache/dnf" \
    --arch "$ARCH" --arch noarch "${EXTRA[@]}" || true
fi
rm -rf "$WORK/emptyroot"

# This repository takes the place of the one on the Rocky media (see below),
# so it needs that one's group definitions: the kickstart installs @core.
rm -rf "$WORK/media-repodata"
xorriso -osirrox on -indev "$IN" -extract "/$VARIANT/repodata" "$WORK/media-repodata" >/dev/null 2>&1
comps="$(ls "$WORK"/media-repodata/*comps*.xml 2>/dev/null | head -1 || true)"
if [ -z "$comps" ]; then
  packed="$(ls "$WORK"/media-repodata/*comps*.xml.* | head -1)"
  comps="$WORK/comps.xml"
  case "$packed" in
    *.xz) xz -dc "$packed" > "$comps" ;;
    *.gz) gzip -dc "$packed" > "$comps" ;;
    *.zst) zstd -dc "$packed" > "$comps" ;;
    *) echo "cannot read group data $packed" >&2; exit 1 ;;
  esac
fi
createrepo_c -q -g "$comps" "$REPO"
echo "   $(ls "$REPO"/Packages/*.rpm | wc -l) packages, $(du -sh "$REPO" | cut -f1)"

log "iso"
awk -v storage="$STORAGE" -v sshkey="$SSHKEY" '
  /^@STORAGE@$/ { gsub(/\\n/, "\n", storage); print storage; next }
  /^@SSHKEY@$/ { print sshkey; next }
  { print }' "$SRC/os/kickstart/rocket-iso.ks.in" > "$WORK/ks.cfg"
# The kickstart corrects a clock that is behind this moment (see its %pre)
sed -i "s/@BUILD_EPOCH@/$(date +%s)/" "$WORK/ks.cfg"
if grep -q '@BUILD_EPOCH@' "$WORK/ks.cfg"; then echo "the build time was not filled into the kickstart" >&2; exit 1; fi
# Two passes. mkksiso embeds the kickstart and updates the boot loaders.
# Then the media's own package repository is swapped for ours: ours is the
# complete, current set, so keeping both would only make the ISO larger
# (and past GitHub's 2 GiB limit for a release file).
rm -f "$OUT" "$WORK/stage1.iso"
mkksiso --ks "$WORK/ks.cfg" -c "inst.text" "$IN" "$WORK/stage1.iso" 2>&1 | grep -E "error|ERROR|FAILURE" || true
[ -s "$WORK/stage1.iso" ] || { echo "mkksiso failed" >&2; exit 1; }
volid="$(xorriso -indev "$WORK/stage1.iso" -pvd_info 2>/dev/null | sed -n 's/^Volume Id *: *//p')"
xorriso -indev "$WORK/stage1.iso" -outdev "$OUT" -boot_image any replay \
  -joliet on -system_id LINUX -compliance joliet_long_names -volid "$volid" \
  -rm_r "/$VARIANT" -- -map "$REPO" "/$VARIANT" 2>&1 | grep -E "FAILURE|SORRY|completed successfully" || true
rm -f "$WORK/stage1.iso"
[ -s "$OUT" ] || { echo "xorriso did not produce $OUT" >&2; exit 1; }
# The boot menu's default entry checks the media against this embedded checksum
implantisomd5 "$OUT" >/dev/null
(cd "$(dirname "$OUT")" && sha256sum "$(basename "$OUT")" > "$(basename "$OUT").sha256")
log "done: $OUT ($(du -h "$OUT" | cut -f1))"
