#!/bin/bash
# Build the ModelRocket installer ISO.
#
#   build-iso.sh ROCKY-MINIMAL.iso OUT.iso [--unattended DISK] [--ssh-key FILE.pub]
#
# Run as root on Rocky Linux 10 of the architecture you are building for
# (the Makefile's "make iso" does this inside the dev VM). Steps:
#   1. build RPMs for labwc and modelrocket from this tree
#   2. download every package they depend on, and make a repository of it all
#   3. add that repository and the kickstart to the Rocky minimal ISO
# The result installs with no network and, like the Rocky ISO it is made
# from, can be written straight to a USB stick.
#
# By default the installer asks which disk to use and nothing else.
# --unattended DISK (for example vda or nvme0n1) answers that too: the disk is
# ERASED without asking. Use it for automated tests, not for an ISO you hand out.
set -euo pipefail

[ $# -ge 2 ] || { sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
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

log "build tools"
rpm -q epel-release >/dev/null 2>&1 || dnf -y -q install epel-release
/usr/bin/crb enable >/dev/null
dnf -y -q install rpm-build createrepo_c lorax dnf-plugins-core rsync tar curl

rm -rf "$TOP" "$REPO" "$LOCAL"
mkdir -p "$TOP"/{SOURCES,SPECS} "$REPO" "$LOCAL" "$WORK/cache"

log "sources"
labwc_version="$(awk '/^Version:/ { print $2 }' "$SRC/packaging/labwc.spec")"
labwc_tar="$WORK/cache/labwc-$labwc_version.tar.gz"
[ -s "$labwc_tar" ] || curl -sSL --fail -o "$labwc_tar" "https://github.com/labwc/labwc/archive/refs/tags/$labwc_version.tar.gz"
cp "$labwc_tar" "$TOP/SOURCES/"
# The tarball is this tree, without build output and without the VM's files
tar -C "$SRC" --transform "s,^\.,modelrocket-$VERSION," \
  --exclude=./.git --exclude=./vm --exclude=./dist --exclude=./runtime/build \
  -czf "$TOP/SOURCES/modelrocket-$VERSION.tar.gz" .

log "build dependencies"
dnf -y -q builddep "$SRC/packaging/labwc.spec" --define "mr_version $VERSION"
dnf -y -q builddep "$SRC/packaging/modelrocket.spec" --define "mr_version $VERSION"

log "rpm: labwc $labwc_version"
rpmbuild -bb --quiet --define "_topdir $TOP" "$SRC/packaging/labwc.spec"
log "rpm: modelrocket $VERSION"
rpmbuild -bb --quiet --define "_topdir $TOP" --define "mr_version $VERSION" "$SRC/packaging/modelrocket.spec"
cp "$TOP"/RPMS/*/*.rpm "$LOCAL/"

log "dependencies"
# Resolved against an empty system, so the set is complete whatever happens
# to be installed on this build machine. Packages already on the Rocky ISO
# come along too; the installer takes the newest of each.
createrepo_c -q "$LOCAL"
# Our own RPMs change on every build; metadata cached for them from an earlier run would not match
rm -rf "$WORK"/cache/dnf/mrlocal-*
dnf -y -q download --resolve --alldeps --destdir "$REPO" \
  --installroot "$WORK/emptyroot" --releasever "$(rpm -E %rhel)" \
  --setopt=reposdir=/etc/yum.repos.d --setopt=varsdir=/etc/dnf/vars --setopt=cachedir="$WORK/cache/dnf" \
  --repofrompath "mrlocal,file://$LOCAL" --setopt=mrlocal.gpgcheck=0 --setopt=mrlocal.metadata_expire=0 \
  --arch "$ARCH" --arch noarch \
  modelrocket openssh-server sudo
rm -rf "$WORK/emptyroot"
createrepo_c -q "$REPO"
echo "   $(ls "$REPO"/*.rpm | wc -l) packages, $(du -sh "$REPO" | cut -f1)"

log "iso"
awk -v storage="$STORAGE" -v sshkey="$SSHKEY" '
  /^@STORAGE@$/ { gsub(/\\n/, "\n", storage); print storage; next }
  /^@SSHKEY@$/ { print sshkey; next }
  { print }' "$SRC/os/kickstart/rocket-iso.ks.in" > "$WORK/ks.cfg"
rm -f "$OUT"
mkksiso --ks "$WORK/ks.cfg" --add "$REPO" -c "inst.text" "$IN" "$OUT" 2>&1 | grep -E "error|ERROR|FAILURE|completed successfully" || true
[ -s "$OUT" ] || { echo "mkksiso did not produce $OUT" >&2; exit 1; }
(cd "$(dirname "$OUT")" && sha256sum "$(basename "$OUT")" > "$(basename "$OUT").sha256")
log "done: $OUT ($(du -h "$OUT" | cut -f1))"
