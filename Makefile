# ModelRocket build system
#
#   make iso         build dist/ModelRocket-<version>-<arch>.iso, the installer people flash to USB
#   make builder     (Mac) create the builder VM for ARCH from the Rocky minimal ISO; needed once
#   make iso-test    build an unattended test ISO, install it in a throwaway VM, screenshot the result
#   make runtime     build rocketjs for this machine (headless backend on macOS) to work on the framework
#   make check       run every app headless and fail on a JavaScript error
#   make clean
#
# The ISO has to be built on Rocky Linux of the target architecture. On a Mac
# the dev VM (vm/vm.sh) is that machine, so "make iso" produces an aarch64 ISO
# there; on a Rocky host it builds natively for the host's architecture
# (run as root, or have sudo).

VERSION := $(shell cat VERSION)
UNAME := $(shell uname -s)
SSH_PORT := 2222
GUEST := rocket@127.0.0.1

# On a Mac, ARCH picks the builder VM: aarch64 (native, fast) or x86_64
# (emulated, slow; "make iso ARCH=x86_64"). The x86_64 builder is created on
# first use with: make builder ARCH=x86_64
ifeq ($(UNAME),Darwin)
ARCH ?= aarch64
ifeq ($(ARCH),x86_64)
SSH_PORT := 2232
VMENV := ARCH=x86_64 VM=rocket-x86_64 SSH_PORT=2232 CPUS=8 MEM=8192
TESTENV := ARCH=x86_64 VM=isotest-x86_64 SSH_PORT=2233 CPUS=6 MEM=6144
else
VMENV := VM=rocket SSH_PORT=2222
TESTENV := VM=isotest SSH_PORT=2223 CPUS=4 MEM=6144
endif
else
ARCH := $(shell uname -m)
endif

SSH := ssh -i vm/ssh/id_ed25519 -p $(SSH_PORT) -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR
SCP := scp -q -i vm/ssh/id_ed25519 -P $(SSH_PORT) -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR

# The Rocky minimal ISO the installer is made from
BASE_ISO ?= $(firstword $(wildcard vm/iso/Rocky-*-$(ARCH)-minimal.iso))
ISO := dist/ModelRocket-$(VERSION)-$(ARCH).iso
TEST_ISO := dist/ModelRocket-$(VERSION)-$(ARCH)-unattended-test.iso

all: runtime

runtime:
	$(MAKE) -C runtime

# Each app must load and draw without a JavaScript error
check: runtime
	@fail=0; for app in apps/demo.js apps/assistant.js apps/pods.js apps/software.js apps/welcome.js apps/shell/panel.js apps/shell/launcher.js apps/shell/wallpaper.js; do \
	  out=$$(ROCKET_APPS=$(CURDIR)/apps runtime/build/rocketjs --lib framework --headless 800x600 --duration 300 $$app 2>&1); \
	  if echo "$$out" | grep -q '^\[error\]'; then echo "FAIL $$app"; echo "$$out" | grep -A3 '^\[error\]'; fail=1; else echo "ok   $$app"; fi; \
	done; exit $$fail

iso: $(ISO)
iso-test-image: $(TEST_ISO)

check-base:
	@test -n "$(BASE_ISO)" -a -f "$(BASE_ISO)" || { echo "No Rocky minimal ISO for $(ARCH) in vm/iso/. Download Rocky-10.x-$(ARCH)-minimal.iso from download.rockylinux.org and verify it against CHECKSUM, or pass BASE_ISO=path."; exit 1; }

ifeq ($(UNAME),Darwin)
# Build inside the dev VM: copy the tree and the base ISO in, build, copy the result out.
# $(1) = output file, $(2) = extra build-iso.sh options (paths are in the guest)
define build_iso
	@$(VMENV) vm/vm.sh status | grep -q running || $(VMENV) vm/vm.sh start
	$(VMENV) vm/vm.sh push
	@$(SSH) $(GUEST) 'test -s /var/tmp/base.iso && [ "$$(stat -c %s /var/tmp/base.iso)" = "$(shell stat -f %z "$(BASE_ISO)")" ]' || { echo "copying the base ISO into the builder"; $(SCP) "$(BASE_ISO)" $(GUEST):/var/tmp/base.iso; }
	@$(SCP) vm/ssh/id_ed25519.pub $(GUEST):/var/tmp/test-key.pub
	$(SSH) $(GUEST) 'sudo bash modelrocket/os/build-iso.sh /var/tmp/base.iso /var/tmp/out.iso $(2)'
	@mkdir -p dist
	$(SCP) $(GUEST):/var/tmp/out.iso $(1)
	$(SCP) $(GUEST):/var/tmp/out.iso.sha256 $(1).sha256.tmp
	@sed 's|out.iso|$(notdir $(1))|' $(1).sha256.tmp > $(1).sha256 && rm -f $(1).sha256.tmp
	@$(SSH) $(GUEST) 'sudo rm -f /var/tmp/out.iso /var/tmp/out.iso.sha256'
	@ls -lh $(1)
endef
TEST_KEY := /var/tmp/test-key.pub
else
define build_iso
	@mkdir -p dist
	sudo bash os/build-iso.sh "$(BASE_ISO)" $(1) $(2)
endef
TEST_KEY := vm/ssh/id_ed25519.pub
endif

SOURCES := $(shell find apps framework os packaging runtime/src runtime/Makefile runtime/protocols VERSION -type f 2>/dev/null)

$(ISO): $(SOURCES) | check-base
	$(call build_iso,$@,)

$(TEST_ISO): $(SOURCES) | check-base
	$(call build_iso,$@,--unattended vda --ssh-key $(TEST_KEY))

# Install the test ISO in a second VM exactly as a PC would boot it, with the
# network cable out, then start it and take a screenshot of what comes up.
iso-test: $(TEST_ISO)
	-$(TESTENV) vm/vm.sh stop
	$(TESTENV) NET=off vm/vm.sh install-iso $(TEST_ISO)
	$(TESTENV) vm/vm.sh start
	$(TESTENV) vm/vm.sh ssh 'for i in $$(seq 60); do pgrep -f shell/panel.js >/dev/null && break; sleep 1; done; sleep 3; rpm -q modelrocket labwc; uname -m; systemctl is-active rocket-session; pgrep -a "labwc|rocketjs"'
	$(TESTENV) vm/vm.sh shot dist/iso-test-$(ARCH).png
	$(TESTENV) vm/vm.sh stop
	@echo "installed system screenshot: dist/iso-test-$(ARCH).png"

# Create the builder VM for ARCH from the Rocky minimal ISO (needed once per architecture)
builder: check-base
	$(VMENV) vm/vm.sh install
	$(VMENV) vm/vm.sh start

clean:
	$(MAKE) -C runtime clean
	rm -rf dist

.PHONY: all runtime builder check iso iso-test iso-test-image check-base clean
