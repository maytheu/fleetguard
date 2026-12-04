# FleetGuard build.
#
# Needs QNX SDP 8.0 with its environment sourced so that `qcc` is on PATH.
#   Raspberry Pi 4 / aarch64 target:  make
#   x86_64 QEMU target:               make ARCH=gcc_ntox86_64
#
# `make test` validates the replay data against the safety rules with the host
# Python (no QNX or hardware needed).

ARCH ?= gcc_ntoaarch64le
CC    := qcc -V$(ARCH)
CFLAGS ?= -O2 -Wall -Wextra

BINS := bin/sensord bin/safetyd bin/uplink

all: $(BINS)

bin:
	mkdir -p bin

bin/sensord: sensord/sensord.c common/fleet.h | bin
	$(CC) $(CFLAGS) -o $@ $<

bin/safetyd: safetyd/safetyd.c common/fleet.h | bin
	$(CC) $(CFLAGS) -o $@ $<

bin/uplink: uplink/uplink.c common/fleet.h | bin
	$(CC) $(CFLAGS) -o $@ $<

test:
	python3 scripts/simulate.py

clean:
	rm -rf bin

.PHONY: all test clean
