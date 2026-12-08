# PitStop - QNX 8.0 build. Requires the QNX SDP 8.0 environment:
#   source ~/qnx800/qnxsdp-env.sh
#   make            # x86_64 (QEMU)
#   make ARCH=aarch64le   # Raspberry Pi 4/5
#
# SPDX-License-Identifier: MIT

ARCH ?= x86_64
ifeq ($(ARCH),x86_64)
  QCC_TARGET := gcc_ntox86_64
else ifeq ($(ARCH),aarch64le)
  QCC_TARGET := gcc_ntoaarch64le
else
  $(error ARCH must be x86_64 or aarch64le)
endif

CC      := qcc -V$(QCC_TARGET)
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Werror=implicit-function-declaration
OUT     := ../build/$(ARCH)

CTL_SRC := libpitctl/pitctl.c
DEPS    := $(wildcard common/*.h) libpitctl/pitctl.h controllers/balance_v2.h

BINS := plantd pitstopd telemd hog balance_v1 balance_v2 \
        v3_crash v3_slow v3_signflip v3_timebomb v3_drift v3_rogue v3_wear v3_lag

all: $(addprefix $(OUT)/,$(BINS))

$(OUT):
	mkdir -p $@

$(OUT)/plantd: plantd/plantd.c $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $< -lm

$(OUT)/pitstopd: pitstopd/pitstopd.c $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $< -lm -lslog2

$(OUT)/telemd: telemd/telemd.c $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $< -lsocket

$(OUT)/hog: tools/hog.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ $<

$(OUT)/balance_v1: controllers/balance_v1.c $(CTL_SRC) $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $< $(CTL_SRC) -lm

$(OUT)/balance_v2: controllers/balance_v2.c $(CTL_SRC) $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $< $(CTL_SRC) -lm

$(OUT)/v3_crash: controllers/faulty.c $(CTL_SRC) $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -DFAULT=1 -o $@ $< $(CTL_SRC) -lm

$(OUT)/v3_slow: controllers/faulty.c $(CTL_SRC) $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -DFAULT=2 -o $@ $< $(CTL_SRC) -lm

$(OUT)/v3_signflip: controllers/faulty.c $(CTL_SRC) $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -DFAULT=3 -o $@ $< $(CTL_SRC) -lm

$(OUT)/v3_timebomb: controllers/faulty.c $(CTL_SRC) $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -DFAULT=4 -o $@ $< $(CTL_SRC) -lm

$(OUT)/v3_drift: controllers/faulty.c $(CTL_SRC) $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -DFAULT=5 -o $@ $< $(CTL_SRC) -lm

$(OUT)/v3_rogue: controllers/faulty.c $(CTL_SRC) $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -DFAULT=6 -o $@ $< $(CTL_SRC) -lm -lsocket

$(OUT)/v3_wear: controllers/faulty.c $(CTL_SRC) $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -DFAULT=7 -o $@ $< $(CTL_SRC) -lm

$(OUT)/v3_lag: controllers/faulty.c $(CTL_SRC) $(DEPS) | $(OUT)
	$(CC) $(CFLAGS) -DFAULT=8 -o $@ $< $(CTL_SRC) -lm

clean:
	rm -rf $(OUT)

.PHONY: all clean
