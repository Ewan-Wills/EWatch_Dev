# Host tests for the casino module (same source as the firmware).
#   make -C test/casino/host test
# Builds the suite from the real source (must PASS), then one build per
# CASINO_MUTANT (each plants a known bug; every one must FAIL).
SRC = ../../../src/apps/modules/casino
SRCS = $(SRC)/casino_logic.cpp $(SRC)/casino_anim.cpp
DEPS = casino_test.cpp $(SRCS) $(SRC)/casino_logic.h $(SRC)/casino_anim.h
CXX = xcrun clang++ -std=c++17 -O2 -Wall -I$(SRC)
MUTANTS = 1 2 3 4 5 6 7 8 9 10 11

all: casino_test

casino_test: $(DEPS)
	$(CXX) -o $@ casino_test.cpp $(SRCS)

mutant_%: $(DEPS)
	$(CXX) -DCASINO_MUTANT=$* -o $@ casino_test.cpp $(SRCS)

test: casino_test $(addprefix mutant_,$(MUTANTS))
	@./casino_test || { echo "SUITE FAILED on the real source"; exit 1; }
	@caught=0; for m in $(MUTANTS); do \
	  if ./mutant_$$m > mutant_$$m.log 2>&1; then echo "mutant $$m SURVIVED (suite missed it)"; exit 1; \
	  else echo "mutant $$m caught: $$(grep -m1 FAIL mutant_$$m.log)"; caught=$$((caught+1)); fi; done; \
	  echo "all $$caught mutants caught"

clean:
	rm -f casino_test mutant_* *.log

.PHONY: all test clean
