#!/bin/bash
# Development VM for ModelRocket on an Apple Silicon Mac (QEMU + HVF, aarch64).
#
#   vm/vm.sh install      unattended Rocky install from the minimal ISO (destroys the disk)
#   vm/vm.sh install-iso ISO   install from a ModelRocket ISO made by os/build-iso.sh, as on real hardware
#   vm/vm.sh start [gui]  boot the installed system; "gui" opens a window, otherwise headless
#   vm/vm.sh stop         shut it down
#   vm/vm.sh ssh [cmd]    shell or command in the guest
#   vm/vm.sh push         copy this source tree to ~/modelrocket in the guest
#   vm/vm.sh provision    push, then run os/provision.sh in the guest
#   vm/vm.sh shot FILE    screenshot of the guest display (PNG)
#   vm/vm.sh click X Y | type TEXT | key NAME    drive the guest's mouse and keyboard
#   vm/vm.sh status
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
# ARCH=x86_64 runs an emulated PC instead of the native aarch64 machine. It is
# several times slower (no hardware acceleration across architectures) and is
# there to build and test the x86_64 installer ISO. Give it its own VM name
# and SSH port: ARCH=x86_64 VM=rocket-x86_64 SSH_PORT=2232 vm/vm.sh ...
ARCH="${ARCH:-aarch64}"
ISO="${ISO:-$HERE/iso/Rocky-10.3-$ARCH-minimal.iso}"
# VM=name selects a second, independent machine (its own disk, state and
# SSH port must differ: VM=isotest SSH_PORT=2223 vm/vm.sh ...)
VM="${VM:-rocket}"
DISK="$HERE/disk/$VM.qcow2"
VARS="$HERE/disk/$VM-vars.fd"
KEY="$HERE/ssh/id_ed25519"
PID="$HERE/run/$VM.pid"
QMP="$HERE/run/$VM-qmp.sock"
SERIAL="$HERE/run/$VM-serial.log"
SSH_PORT="${SSH_PORT:-2222}"
CPUS="${CPUS:-8}"
MEM="${MEM:-12288}"
DISK_SIZE="${DISK_SIZE:-48G}"
QEMU_SHARE="$(brew --prefix qemu)/share/qemu"
if [ "$ARCH" = x86_64 ]; then
  FW="$QEMU_SHARE/edk2-x86_64-code.fd"
  # -cpu max: Rocky 10 needs the x86-64-v3 instruction set
  MACHINE=(qemu-system-x86_64 -machine q35 -accel tcg,thread=multi -cpu max)
  CONSOLE=ttyS0
else
  FW="$QEMU_SHARE/edk2-aarch64-code.fd"
  MACHINE=(qemu-system-aarch64 -machine virt,highmem=on -accel hvf -cpu host)
  CONSOLE=ttyAMA0
fi
SSH_OPTS=(-i "$KEY" -p "$SSH_PORT" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=5)

mkdir -p "$HERE/disk" "$HERE/run" "$HERE/ssh" "$HERE/iso"

ensure_key() {
  [ -f "$KEY" ] || ssh-keygen -q -t ed25519 -N "" -C "modelrocket-dev-vm" -f "$KEY"
}

running() { [ -f "$PID" ] && kill -0 "$(cat "$PID")" 2>/dev/null; }

# A fresh disk and an empty firmware variable store
new_disk() {
  rm -f "$DISK" "$VARS"
  qemu-img create -q -f qcow2 "$DISK" "$DISK_SIZE"
  if [ "$ARCH" = x86_64 ]; then cp "$QEMU_SHARE/edk2-i386-vars.fd" "$VARS"
  else dd if=/dev/zero of="$VARS" bs=1m count=64 2>/dev/null; fi
}

# Shared machine definition, as the array QEMU. virtio-gpu gives the guest a
# KMS display; the tablet makes pointer positions absolute so scripted clicks land.
qemu_base() {
  # NET=off leaves the machine without a network card (to prove an ISO installs offline)
  NETDEV=(-netdev "user,id=n0,hostfwd=tcp:127.0.0.1:$SSH_PORT-:22" -device virtio-net-pci,netdev=n0)
  if [ "${NET:-on}" = off ]; then NETDEV=(-nic none); fi
  QEMU=("${MACHINE[@]}" -smp "$CPUS" -m "$MEM"
    -drive "if=pflash,format=raw,readonly=on,file=$FW"
    -drive "if=pflash,format=raw,file=$VARS"
    -device virtio-gpu-pci,xres=1280,yres=800
    -device qemu-xhci -device usb-kbd -device usb-tablet
    -drive "if=virtio,format=qcow2,file=$DISK"
    "${NETDEV[@]}"
    -device virtio-rng-pci
    -qmp "unix:$QMP,server,nowait"
    -serial "file:$SERIAL"
    -pidfile "$PID")
  # RTC=2020-01-01 starts the machine with its clock set to that date (a
  # laptop with a dead clock battery), instead of the host's time
  if [ -n "${RTC:-}" ]; then QEMU+=(-rtc "base=$RTC"); fi
}

wait_ssh() {
  local tries="${1:-120}"
  for _ in $(seq "$tries"); do
    if ssh "${SSH_OPTS[@]}" rocket@127.0.0.1 true 2>/dev/null; then return 0; fi
    sleep 2
  done
  echo "guest did not answer on ssh" >&2
  return 1
}

cmd_install() {
  [ -f "$ISO" ] || { echo "missing $ISO (see README: download the Rocky minimal ISO)" >&2; exit 1; }
  running && { echo "VM is running; stop it first" >&2; exit 1; }
  ensure_key
  new_disk

  # Boot the installer's own kernel directly so the kickstart can be named on
  # its command line; the ISO itself is not modified.
  local work="$HERE/run/install"
  rm -rf "$work"; mkdir -p "$work"
  bsdtar -xf "$ISO" -C "$work" images/pxeboot/vmlinuz images/pxeboot/initrd.img
  local label
  label="$(bsdtar -xOf "$ISO" EFI/BOOT/grub.cfg | grep -oE 'LABEL=[^ ]+' | head -1 | cut -d= -f2)"
  sed -e "s|@SSH_KEY@|$(cat "$KEY.pub")|" -e "s|@DISK@|vda|" "$ROOT/os/kickstart/rocket.ks.in" > "$work/rocket.ks"

  (cd "$work" && exec python3 -m http.server 8099 --bind 127.0.0.1 >/dev/null 2>&1) &
  local http=$!
  trap 'kill '"$http"' 2>/dev/null || true' EXIT

  echo "installing (label $label); progress in $SERIAL"
  : > "$SERIAL"
  qemu_base
  "${QEMU[@]}" -display none -no-reboot \
    -drive "if=none,id=cd,format=raw,readonly=on,file=$ISO" -device virtio-scsi-pci -device scsi-cd,drive=cd \
    -kernel "$work/images/pxeboot/vmlinuz" -initrd "$work/images/pxeboot/initrd.img" \
    -append "inst.stage2=hd:LABEL=$label inst.ks=http://10.0.2.2:8099/rocket.ks inst.text console=$CONSOLE inst.notmux"
  rm -f "$PID"
  echo "install finished"
}

# Boot a remastered ISO the way a real machine would (firmware, then the
# ISO's own boot loader and embedded kickstart). QEMU exits when the
# installer reboots.
cmd_install_iso() {
  local iso="${1:?usage: vm/vm.sh install-iso ISO}"
  running && { echo "VM is running; stop it first" >&2; exit 1; }
  ensure_key
  new_disk
  : > "$SERIAL"
  qemu_base
  "${QEMU[@]}" -display none -no-reboot \
    -drive "if=none,id=cd,format=raw,readonly=on,file=$iso" -device virtio-scsi-pci -device scsi-cd,drive=cd,bootindex=1
  rm -f "$PID"
  echo "install finished"
}

cmd_start() {
  running && { echo "already running"; return; }
  [ -f "$DISK" ] || { echo "no disk; run: vm/vm.sh install" >&2; exit 1; }
  ensure_key
  : > "$SERIAL"
  qemu_base
  if [ "${1:-}" = "gui" ]; then
    "${QEMU[@]}" -display cocoa &
  else
    "${QEMU[@]}" -display none -daemonize
  fi
  wait_ssh && echo "guest is up: vm/vm.sh ssh"
}

cmd_stop() {
  running || { echo "not running"; return; }
  ssh "${SSH_OPTS[@]}" rocket@127.0.0.1 sudo poweroff 2>/dev/null || true
  for _ in $(seq 30); do running || break; sleep 1; done
  if running; then kill "$(cat "$PID")"; fi
  rm -f "$PID"
  echo "stopped"
}

cmd_push() {
  rsync -a --delete -e "ssh ${SSH_OPTS[*]}" \
    --exclude .git --exclude 'vm/iso' --exclude 'vm/disk' --exclude 'vm/run' --exclude 'vm/ssh' --exclude 'runtime/build' \
    "$ROOT/" rocket@127.0.0.1:modelrocket/
}

case "${1:-}" in
  install) cmd_install ;;
  install-iso) cmd_install_iso "${2:-}" ;;
  start) cmd_start "${2:-}" ;;
  stop) cmd_stop ;;
  status) if running; then echo "running (pid $(cat "$PID"))"; else echo "stopped"; fi ;;
  ssh) shift; exec ssh "${SSH_OPTS[@]}" rocket@127.0.0.1 "$@" ;;
  push) cmd_push ;;
  provision) cmd_push; shift; exec ssh "${SSH_OPTS[@]}" rocket@127.0.0.1 "sudo bash modelrocket/os/provision.sh $*" ;;
  shot|click|move|type|key|scroll) exec python3 "$HERE/qmp.py" "$QMP" "$@" ;;
  *) sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac
