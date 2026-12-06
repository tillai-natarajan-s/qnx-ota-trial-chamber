# Top-level Makefile
# Usage (from cmd after C:\qnx800\qnxsdp-env.bat):
#   make                          -> x86_64 (QNX VM), SIM=1
#   make TARGET=aarch64le SIM=0   -> Raspberry Pi 5
#   make MONOLITHIC=1             -> baseline build (librx inside drivectl, no guard)
#   make clean

TARGET     ?= x86_64
SIM        ?= 1
MONOLITHIC ?= 0

CC      = qcc -Vgcc_nto$(TARGET)
CFLAGS  = -Wall -O2 -g -Isrc/common -Isrc/librx
ifeq ($(SIM),1)
CFLAGS += -DSIM
endif
ifeq ($(MONOLITHIC),1)
CFLAGS += -DMONOLITHIC
endif

OUT   = bin/$(TARGET)
MODS  = drivectl step_rm uart_gw firewall shadow contractd verdictd otaguard evidence hmi
BINS  = $(addprefix $(OUT)/,$(MODS))
LIBRX = src/librx/librx.c

all: $(BINS)

# drivectl and shadow link librx
$(OUT)/drivectl: src/drivectl/main.c $(LIBRX)
	$(CC) $(CFLAGS) -o $@ $^
$(OUT)/shadow: src/shadow/main.c $(LIBRX)
	$(CC) $(CFLAGS) -o $@ $^

$(OUT)/%: src/%/main.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	-rm -f $(BINS)

.PHONY: all clean
