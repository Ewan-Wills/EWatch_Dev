# Pedometer step detector host test (no watch needed).
#   make check   build, generate traces, run the suite, then prove the checker
#                can fail (dead detector + a detector with regulation removed)
#   make test    just the suite
# Compiles the firmware's own src/apps/modules/pedometer/step_detector.c.
MOD  := ../../../src/apps/modules/pedometer
SOAK := $(wildcard ../../../companions/wakesoak/soak_logs/wakegest-*.csv)
CC   ?= cc
CFLAGS := -O2 -std=c99 -Wall -Wextra -I$(MOD)
OUT  := out

all: check

$(OUT)/step_test: step_test.c $(MOD)/step_detector.c $(MOD)/step_detector.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ step_test.c $(MOD)/step_detector.c

# Broken on purpose: regulation off and no minimum interval.
$(OUT)/step_test_noreg: step_test.c $(MOD)/step_detector.c $(MOD)/step_detector.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -DSD_REG_STEPS=1 -DSD_MIN_INTERVAL_MS=40 -o $@ step_test.c $(MOD)/step_detector.c

$(OUT)/manifest.csv: gen_traces.py
	python3 gen_traces.py $(OUT)

test: $(OUT)/step_test $(OUT)/manifest.csv
	./$(OUT)/step_test $(OUT) $(SOAK)

check: test $(OUT)/step_test_noreg
	@echo; echo "== must FAIL: detector disconnected (--dead) =="
	@if ./$(OUT)/step_test $(OUT) --dead $(SOAK); then echo "CHECKER BROKEN: dead detector passed"; exit 1; else echo "ok: dead detector fails"; fi
	@echo; echo "== must FAIL: regulation + min interval removed =="
	@if ./$(OUT)/step_test_noreg $(OUT) $(SOAK); then echo "CHECKER BROKEN: no-regulation detector passed"; exit 1; else echo "ok: broken detector fails"; fi
	@echo; echo "CHECK: PASS (suite passes, both broken detectors fail)"

clean:
	rm -rf $(OUT)

.PHONY: all test check clean
