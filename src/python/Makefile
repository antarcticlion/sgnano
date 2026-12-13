# sgnano の MicroPython（2026-10-30）。ホスト試験（CROSS=0）と RP2350 の静的ライブラリ（CROSS=1）。
#   make -C src/python                 … ホストの REPL（build_micropython/host/firmware.elf）
#   make -C src/python CROSS=1         … RP2350 の libmicropython.a（build_micropython/rp2350）
CROSS ?= 0
ifeq ($(CROSS),1)
BUILD = ../../build_micropython/rp2350
else
BUILD = ../../build_micropython/host
endif

include ../../third_party/micropython/py/mkenv.mk

ifeq ($(CROSS),1)
CROSS_COMPILE ?= arm-none-eabi-
endif

# qstr definitions (must come before including py.mk)
QSTR_DEFS = qstrdefsport.h

# MicroPython feature configurations
MICROPY_ROM_TEXT_COMPRESSION ?= 1

# include py core make definitions
include $(TOP)/py/py.mk

INC += -I.
INC += -I$(TOP)
INC += -I$(BUILD)
INC += -I../../src
INC += -I../../src/ruby
INC += -I../../sdk/sgx/include

ifeq ($(CROSS),1)
CFLAGS += $(INC) -Wall -Werror -std=c99 -Os -DNDEBUG \
          -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp \
          -ffunction-sections -fdata-sections -fno-common
CSUPEROPT = -O2   # VM と GC だけ（py.mk が vm.o・gc.o に付ける）。-Os より速い（2026-10-31）
else
CFLAGS += $(INC) -Wall -Werror -Wdouble-promotion -Wfloat-conversion -std=c99 -Os -DNDEBUG \
          -fdata-sections -ffunction-sections
CSUPEROPT = -Os
# NaN boxing（REPR_D）はポインタが 32 ビットの前提。64 ビットのホストでは組み込みの名前も引けなかったので、実機と同じ 32 ビットで組む（2026-11-01）
CFLAGS += -m32
LDFLAGS += -m32
endif

LIBS = -lm

ifeq ($(CROSS),1)
SRC_C = \
	mphalport.c \
	shared/readline/readline.c \
	shared/runtime/pyexec.c \
	shared/runtime/stdout_helpers.c \
	extmod/modtime.c \
	extmod/modframebuf.c \
	extmod/modrandom.c \
	extmod/modjson.c \
	extmod/modbinascii.c \
	extmod/modheapq.c \
	extmod/modhashlib.c \
	modfft.c \
	pysheet.c \
	modsocket.c \
	modmachine.c \
	modmachine_gfx.c \
	modipc.c \
	modos.c \
	sys_stdio.c \
	sgopen.c

SRC_QSTR += \
	mphalport.c \
	shared/readline/readline.c \
	shared/runtime/pyexec.c \
	extmod/modtime.c \
	extmod/modframebuf.c \
	extmod/modrandom.c \
	extmod/modjson.c \
	extmod/modbinascii.c \
	extmod/modheapq.c \
	extmod/modhashlib.c \
	modfft.c \
	pysheet.c \
	modsocket.c \
	modmachine.c \
	modmachine_gfx.c \
	modipc.c \
	modos.c \
	sys_stdio.c \
	sgopen.c
# hashlib の mbedTLS の頭（ファームと同じ設定ファイル。中身はファームの sgnano_mbedtls が持つ）
PICO_SDK_PATH ?= $(HOME)/pico-sdk
CFLAGS += -I$(PICO_SDK_PATH)/lib/mbedtls/include -DMBEDTLS_CONFIG_FILE='"$(abspath ../net/mbedtls_sgnano_config.h)"'
else
SRC_C = \
	main.c \
	uart_core.c \
	shared/libc/printf.c \
	shared/readline/readline.c \
	shared/runtime/pyexec.c \
	shared/runtime/stdout_helpers.c \
	shared/runtime/sys_stdio_mphal.c

SRC_C += extmod/modjson.c extmod/modbinascii.c extmod/modheapq.c sgopen.c
SRC_QSTR += shared/readline/readline.c shared/runtime/pyexec.c shared/runtime/sys_stdio_mphal.c extmod/modjson.c extmod/modbinascii.c extmod/modheapq.c sgopen.c
endif

OBJ += $(PY_CORE_O)
OBJ += $(addprefix $(BUILD)/, $(SRC_C:.c=.o))

ifeq ($(CROSS),1)
LIBMICROPYTHON = libmicropython.a
all: $(BUILD)/$(LIBMICROPYTHON)
else
PROG = firmware.elf   # リンクは mkrules.mk の $(BUILD)/$(PROG) の規則で（2026-11-01。それまで規則が無く組めなかった）
endif

include $(TOP)/py/mkrules.mk
