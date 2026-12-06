CC      ?= cc
TARGET  ?= posix
# sgnano の中に取り込んだ（2026-10-31）: src/basic から 2 つ上
SGNANO_DIR ?= $(abspath $(CURDIR)/../..)
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
CFLAGS  += -Wall -Wextra -Wno-unused-parameter -Wno-clobbered -Iinclude
ifeq ($(TARGET),minimal)
CFLAGS  += -DSG_TARGET_MINIMAL
endif
LDFLAGS ?=
LDLIBS  += -lm

BUILD   := build
VM_SRC      := $(wildcard src/vm/*.c)
COMPILER_SRC:= $(wildcard src/compiler/*.c)
# R03: the grammar (bison) and the words (flex) are generated into build/gen
GEN         := $(BUILD)/gen
GEN_SRC     := $(GEN)/parser.c $(GEN)/lexer.c
GEN_OBJ     := $(BUILD)/gen/parser.o $(BUILD)/gen/lexer.o
BISON       ?= bison
FLEX        ?= flex
TARGET_SRC  := $(wildcard src/target/$(TARGET)/*.c)
HEADERS     := $(wildcard include/sgbasic/*.h)

VM_OBJ      := $(VM_SRC:%.c=$(BUILD)/%.o)
COMPILER_OBJ:= $(COMPILER_SRC:%.c=$(BUILD)/%.o)
TARGET_OBJ  := $(TARGET_SRC:%.c=$(BUILD)/%.o)

LIBS := libsgbasic.a libsgbasiccompiler.a libsgbasictarget_$(TARGET).a

.PHONY: all clean test bench targets sgnano test-heap

all: sgbasic

libsgbasic.a: $(VM_OBJ)
	$(AR) rcs $@ $^

libsgbasiccompiler.a: $(COMPILER_OBJ) $(GEN_OBJ)
	$(AR) rcs $@ $^

libsgbasictarget_$(TARGET).a: $(TARGET_OBJ)
	$(AR) rcs $@ $^

sgbasic: src/main.o $(LIBS)
	$(CC) $(LDFLAGS) -o $@ src/main.o -L. -lsgbasiccompiler -lsgbasic -lsgbasictarget_$(TARGET) $(LDLIBS)

$(GEN)/parser.c $(GEN)/parser.h: src/compiler/parser.y
	@mkdir -p $(GEN)
	$(BISON) -Wall -Werror -o $(GEN)/parser.c --header=$(GEN)/parser.h $<

$(GEN)/lexer.c: src/compiler/lexer.l $(GEN)/parser.h
	@mkdir -p $(GEN)
	$(FLEX) -o $@ $<

$(GEN)/%.o: $(GEN)/%.c $(HEADERS) src/compiler/ast.h src/compiler/lexer_extra.h src/compiler/keywords.def
	$(CC) $(CFLAGS) -Wno-unused-function -Wno-sign-compare -Isrc/compiler -I$(GEN) -c -o $@ $<

$(BUILD)/src/compiler/%.o: src/compiler/%.c $(HEADERS) src/compiler/ast.h src/compiler/lexer_extra.h $(GEN)/parser.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Isrc/compiler -I$(GEN) -c -o $@ $<

$(BUILD)/%.o: %.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

src/main.o: src/main.c $(HEADERS)
	$(CC) $(CFLAGS) -c -o $@ $<

test: sgbasic
	python3 tests/run_tests.py

bench: sgbasic
	./sgbasic -q examples/mandel.bas

sgnano:
	./targets/sgnano/build.sh

test-heap:
	$(CC) -O2 -g -std=c11 -Iinclude -I$(SGNANO_DIR)/sdk/sgx/include \
	    -Isrc/target/sgnano -o build/sgx_heap_test \
	    tests/sgx_heap_test.c src/target/sgnano/sgx_heap.c
	./build/sgx_heap_test

targets:
	@echo "Supported targets: posix minimal sgnano"
	@echo "Current target: $(TARGET)"

clean:
	rm -rf $(BUILD) src/main.o $(LIBS) sgbasic sgbasic.sgx
