CC      ?= cc
SGNANO_DIR ?= ../..
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -Wall -Wextra -Wno-unused-parameter -I src -I src/core
LDFLAGS ?=
LDLIBS  += -lm

CORE_SRC := $(wildcard src/core/*.c)
BUILD    := build

.PHONY: all test test-ui demos analyze clean sgx

all: test

test: $(BUILD)/test_core
	python3 tests/check_version.py
	$(BUILD)/test_core /tmp/sgcalc_test.ods /tmp/sgcalc_test.fods
	python3 tests/check_ods.py /tmp/sgcalc_test.ods
	python3 tests/make_ext_ods.py /tmp/sgcalc_ext.ods
	$(BUILD)/test_core --read-ext /tmp/sgcalc_ext.ods
	python3 tests/check_demos.py

$(BUILD)/test_core: tests/test_core.c $(CORE_SRC) src/core/*.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ tests/test_core.c $(CORE_SRC) $(LDFLAGS) $(LDLIBS)

APP_SRC := $(wildcard src/app/*.c)
APP_HDR := $(wildcard src/app/*.h)
CORE_HDR := $(wildcard src/core/*.h)
$(BUILD)/host_ui: tests/host_ui.c $(APP_SRC) $(CORE_SRC) $(APP_HDR) $(CORE_HDR)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Wno-format-truncation -fsanitize=address,undefined -fno-omit-frame-pointer \
	    -I src/app -I $(SGNANO_DIR)/sdk/sgx/include -o $@ \
	    tests/host_ui.c $(APP_SRC) $(CORE_SRC) $(LDFLAGS) $(LDLIBS)

test-ui: $(BUILD)/host_ui
	rm -rf $(BUILD)/ui BOOK1.ods
	ASAN_OPTIONS=detect_leaks=0 $(BUILD)/host_ui
	python3 tests/check_ui.py
	rm -rf $(BUILD)/ui
	ASAN_OPTIONS=detect_leaks=0 $(BUILD)/host_ui examples/budget.ods graph
	python3 tests/check_graph_ui.py
	rm -rf $(BUILD)/ui
	ASAN_OPTIONS=detect_leaks=0 $(BUILD)/host_ui tests/format_sample.csv format
	python3 tests/check_format_ui.py
	rm -rf $(BUILD)/ui
	ASAN_OPTIONS=detect_leaks=0 $(BUILD)/host_ui tests/format_sample.csv mods
	python3 tests/check_mods_ui.py

$(BUILD)/make_demos: tools/make_demos.c $(CORE_SRC) $(CORE_HDR)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ tools/make_demos.c $(CORE_SRC) $(LDFLAGS) $(LDLIBS)

# Regenerate the committed demo files under demo/ (run from the project root).
demos: $(BUILD)/make_demos
	$(BUILD)/make_demos

analyze:
	./scripts/analyze.sh

sgx:
	./build_sgx.sh

clean:
	rm -rf $(BUILD) sgcalc.sgx BOOK1.ods
