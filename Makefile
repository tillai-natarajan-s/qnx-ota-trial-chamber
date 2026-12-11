# Top-level Makefile
# Usage (Windows: cmd, after C:\qnx800\qnxsdp-env.bat):
#   make                          -> x86_64 QNX VM, simulated actuator (SIM=1)
#   make baseline                 -> no-guard baseline binaries in bin/x86_64-mono (for the side-by-side demo)
#   make TARGET=aarch64le SIM=0   -> Raspberry Pi 5
#   make clean
# Host self-test (any PC with gcc, no QNX needed):
#   make hosttest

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

ifeq ($(MONOLITHIC),1)
OUT   = bin/$(TARGET)-mono
else
OUT   = bin/$(TARGET)
endif
MODS  = drivectl step_rm uart_gw firewall shadow contractd verdictd otaguard evidence hmi
BINS  = $(addprefix $(OUT)/,$(MODS))

C     = src/common
LIBRX = src/librx/librx.c
HDRS  = $(wildcard $(C)/*.h) src/librx/librx.h

all: $(BINS)

$(OUT):
	mkdir -p $@
$(BINS): | $(OUT)

# baseline = today's vehicle: same code, no guard. Builds into bin/<target>-mono
baseline:
	$(MAKE) MONOLITHIC=1 $(addprefix bin/$(TARGET)-mono/,drivectl step_rm uart_gw firewall)

$(OUT)/drivectl: src/drivectl/main.c $(LIBRX) $(C)/util.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/drivectl/main.c $(LIBRX) $(C)/util.c
$(OUT)/step_rm: src/step_rm/main.c $(C)/util.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/step_rm/main.c $(C)/util.c
$(OUT)/uart_gw: src/uart_gw/main.c $(C)/frame.c $(C)/tbmsim.c $(C)/util.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/uart_gw/main.c $(C)/frame.c $(C)/tbmsim.c $(C)/util.c
$(OUT)/firewall: src/firewall/main.c $(C)/fwpolicy.c $(C)/util.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/firewall/main.c $(C)/fwpolicy.c $(C)/util.c
$(OUT)/shadow: src/shadow/main.c $(LIBRX) $(C)/util.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/shadow/main.c $(LIBRX) $(C)/util.c
$(OUT)/contractd: src/contractd/main.c src/contractd/contract.c src/contractd/contract.h $(C)/fwpolicy.c $(C)/util.c $(HDRS)
	$(CC) $(CFLAGS) -Isrc/contractd -o $@ src/contractd/main.c src/contractd/contract.c $(C)/fwpolicy.c $(C)/util.c -lm
$(OUT)/evidence: src/evidence/main.c src/evidence/record.c src/evidence/record.h $(C)/sha256.c $(C)/util.c $(HDRS)
	$(CC) $(CFLAGS) -Isrc/evidence -o $@ src/evidence/main.c src/evidence/record.c $(C)/sha256.c $(C)/util.c -lsocket
$(OUT)/verdictd: src/verdictd/main.c $(C)/fwpolicy.c $(C)/util.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/verdictd/main.c $(C)/fwpolicy.c $(C)/util.c

$(OUT)/%: src/%/main.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $<

clean:
	-rm -f $(BINS)

# ---- host self-test: codec + librx + software sender, plain gcc ----
hosttest:
	gcc -Wall -O2 -Isrc/common -Isrc/librx -o tests/host_test tests/host_test.c \
	    $(C)/frame.c $(C)/tbmsim.c $(LIBRX)
	./tests/host_test
	gcc -Wall -O2 -Isrc/common -o tests/fwpolicy_test tests/fwpolicy_test.c \
	    $(C)/fwpolicy.c $(C)/frame.c $(C)/tbmsim.c
	./tests/fwpolicy_test
	gcc -Wall -O2 -Isrc/common -Isrc/contractd -o tests/contract_test tests/contract_test.c \
	    src/contractd/contract.c $(C)/fwpolicy.c $(C)/frame.c $(C)/tbmsim.c -lm
	./tests/contract_test
	gcc -Wall -O2 -Isrc/common -Isrc/evidence -o tests/record_test tests/record_test.c src/evidence/record.c $(C)/sha256.c
	gcc -Wall -O2 -Isrc/common -Istm32/app/stm_32/Core/Inc -o tests/guard_rx_test tests/guard_rx_test.c \
	    stm32/app/stm_32/Core/Src/guard_rx.c $(C)/frame.c
	./tests/guard_rx_test
	python3 tests/verify_bundle.py $$(./tests/record_test otg-demo-key) otg-demo-key

.PHONY: all clean hosttest baseline
