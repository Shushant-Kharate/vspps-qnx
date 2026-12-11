# VSPPS target build for QNX SDP 8.0 (qcc).
#   source ~/qnx800/qnxsdp-env.sh      (Windows: qnxsdp-env.bat)
#   make                    # x86_64 (QEMU)
#   make ARCH=aarch64le     # Raspberry Pi 4/5 and other ARM targets
#   make install TARGET=root@172.31.1.11   # copy binaries + cockpit + scripts to /data/vspps on the target
#   make install TARGET=qnxvm SSH_OPTS="-F ../build/vm/key/ssh_config"   # the QEMU VM from qnx-qemu.cmd
#
# Off-target checks without the SDP: `python tools/check_c.py` from the repo root.

ARCH    ?= x86_64
CC       = qcc
VARIANT  = -Vgcc_nto$(ARCH)
CFLAGS  ?= -O2 -g
override CFLAGS += $(VARIANT) -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Isrc -Igenerated -D_QNX_SOURCE
LDLIBS_COMMON = -lm
OUT      = build/$(ARCH)
TARGET  ?= root@172.31.1.11
DEST    ?= /data/vspps
# extra ssh/scp options, e.g. SSH_OPTS="-F ../build/vm/key/ssh_config" TARGET=qnxvm for the QEMU VM
SSH_OPTS ?=

COMMON   = src/ppsio.c src/guard_core.c src/vehicle_model.c src/rt_qnx.c generated/vss_signals.c
PROGS    = $(OUT)/vsbrokerd $(OUT)/vss_feeder $(OUT)/vss_guard $(OUT)/vss_gateway $(OUT)/cpu_hog

.PHONY: all clean install check-sdp

all: check-sdp $(PROGS)

check-sdp:
	@command -v $(CC) >/dev/null 2>&1 || { echo "qcc not found: source qnxsdp-env.sh from your QNX SDP 8.0 install first"; exit 1; }

$(OUT):
	mkdir -p $(OUT)

$(OUT)/vss_feeder: src/vss_feeder.c $(COMMON) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS_COMMON)

# slog2 is QNX's system logger; build with VSPPS_NO_SLOG2=1 to drop it
ifeq ($(VSPPS_NO_SLOG2),1)
GUARD_FLAGS = -DVSPPS_NO_SLOG2
GUARD_LIBS  =
else
GUARD_FLAGS =
GUARD_LIBS  = -lslog2
endif

$(OUT)/vss_guard: src/vss_guard.c $(COMMON) | $(OUT)
	$(CC) $(CFLAGS) $(GUARD_FLAGS) -o $@ $^ $(GUARD_LIBS) $(LDLIBS_COMMON)

$(OUT)/vss_gateway: src/vss_gateway.c src/gateway_core.c $(COMMON) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $^ -lsocket $(LDLIBS_COMMON)

# PPS-compatible broker (resource manager) for SDP 8.0, which ships no pps server
$(OUT)/vsbrokerd: src/vsbrokerd.c src/broker_core.c src/vss_policy.c src/ppsio.c generated/vss_signals.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(OUT)/cpu_hog: src/cpu_hog.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ $^

install: all
	ssh $(SSH_OPTS) $(TARGET) "mkdir -p $(DEST)/web"
	scp $(SSH_OPTS) $(PROGS) $(wildcard scripts/*.sh) $(TARGET):$(DEST)/
	scp $(SSH_OPTS) ../web/index.html $(TARGET):$(DEST)/web/
	ssh $(SSH_OPTS) $(TARGET) "chmod +x $(DEST)/*.sh $(DEST)/vsbrokerd $(DEST)/vss_feeder $(DEST)/vss_guard $(DEST)/vss_gateway $(DEST)/cpu_hog"

clean:
	rm -rf build
