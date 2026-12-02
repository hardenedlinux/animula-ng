# SPDX-License-Identifier: GPL-2.0-or-later
#
# animula-ng build.
#
#   make                    linux userland VM (build/linux/animula-vm)
#   make VOS=boom-um        boom layer simulated in userland (kernel tier,
#                           same allocator as the module, no libc malloc)
#   make test               run the laco corpus on linux and boom-um
#   make asan / ubsan       sanitizer builds + corpus
#   make fuzz               libFuzzer target for lef loading + verifier
#   make eva                Frama-C Eva on the core
#   make cbmc               CBMC bounded checks on the lef decoder
#   make kmod KDIR=...      Linux kernel module (vos/boom)
#   make prim-table         regenerate core/prim_table.h from the spec
#   make hooks              use tools/git-hooks (pre-commit clang-format)
#   make format             clang-format every C source (not the submodule)
#   make clean

VOS      ?= linux
CC       ?= cc
BUILD    ?= build/$(VOS)$(SUFFIX)
DISPATCH ?=

# Same semantic switches as the kernel, on every layer.
SEMFLAGS := -fno-strict-overflow -fno-strict-aliasing
WARN     := -Wall -Wextra -Werror -Wconversion -Wsign-conversion \
            -Wshadow -Wstrict-prototypes -Wmissing-prototypes
CFLAGS   ?= -O2 -g
CFLAGS   += -std=gnu11 $(SEMFLAGS) $(WARN) $(DISPATCH)

CORE_SRC := core/heap.c core/verify.c core/interp.c core/prim.c core/print.c \
            core/learn.c core/csexp.c core/sig.c
# sonicboom-lite (submodule): only what the VM calls
SBL_SRC  := sonicboom-lite/src/learn.c sonicboom-lite/src/blake2s.c
SBL_INC  := -Isonicboom-lite/include -Isonicboom-lite/src

ifeq ($(VOS),linux)
VOS_SRC  := vos/linux/vos_linux.c
VOS_DEF  :=
CORPUS    = tests/run-corpus.sh $(1) full
else ifeq ($(VOS),boom-um)
VOS_SRC  := vos/boom-um/vos_boom_um.c vos/boom/boom_pool.c
VOS_DEF  := -DAN_KERNEL -DAN_VOS_BOOM_UM
CORPUS    = true
else
$(error unknown VOS '$(VOS)' (linux, boom-um; the module is 'make kmod'))
endif

OBJS := $(patsubst %.c,$(BUILD)/%.o,$(CORE_SRC) $(VOS_SRC) $(SBL_SRC) tools/animula-vm.c)
CORE_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(CORE_SRC) $(VOS_SRC) $(SBL_SRC))

SIGN_OBJS := $(patsubst %.c,$(BUILD)/%.o,core/sig.c core/heap.c vos/linux/vos_linux.c sonicboom-lite/src/blake2s.c tools/animula-sign.c)

all: $(BUILD)/animula-vm $(if $(filter linux,$(VOS)),$(BUILD)/animula-sign)

$(BUILD)/animula-vm: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

$(BUILD)/animula-sign: $(SIGN_OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

$(BUILD)/test-boom: $(CORE_OBJS) $(BUILD)/tests/test_boom.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

$(BUILD)/%.o: %.c core/an.h core/an_internal.h core/prim_table.h vos/vos.h vos/vos_types.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(VOS_DEF) $(SBL_INC) -c -o $@ $<

# sonicboom-lite keeps its own style: no -Wconversion/-Werror on it.
# Its hashes rely on unsigned wrap-around (defined behaviour), so
# -fsanitize=integer is applied to animula-ng's own code only.
comma := ,
$(BUILD)/sonicboom-lite/%.o: sonicboom-lite/%.c
	@mkdir -p $(dir $@)
	$(CC) $(subst -fsanitize=undefined$(comma)integer,-fsanitize=undefined,$(filter-out -Werror -Wconversion -Wsign-conversion -Wmissing-prototypes -Wstrict-prototypes -Wshadow -std=gnu11,$(CFLAGS))) -std=c11 $(SBL_INC) -c -o $@ $<

prim-table:
	guile --no-auto-compile tools/gen-prim-table.scm spec/isa-spec.scm c \
	  > core/prim_table.h

# laco's helper registrations, generated from the same spec
laco-helpers:
	@mkdir -p build
	guile --no-auto-compile tools/gen-prim-table.scm spec/isa-spec.scm laco \
	  > build/prim-helpers.scm
	@echo "copy build/prim-helpers.scm to laco/prim-helpers.scm in laco"

# ---------------------------------------------------------------- tests
test: all
	tests/run-corpus.sh $(BUILD)/animula-vm full
	tests/run-kernel.sh $(BUILD)/animula-vm
	tests/run-sig.sh $(BUILD)/animula-vm build/linux/animula-sign
	$(MAKE) VOS=boom-um
	tests/run-kernel.sh build/boom-um/animula-vm
	tests/run-sig.sh build/boom-um/animula-vm build/linux/animula-sign
	$(MAKE) VOS=boom-um build/boom-um/test-boom
	build/boom-um/test-boom

test-switch:
	$(MAKE) SUFFIX=-switch DISPATCH=-DAN_DISPATCH_SWITCH
	$(call CORPUS,build/$(VOS)-switch/animula-vm)
	tests/run-kernel.sh build/$(VOS)-switch/animula-vm

asan:
	$(MAKE) SUFFIX=-asan CC=clang \
	  CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all"
	$(call CORPUS,build/$(VOS)-asan/animula-vm)
	tests/run-kernel.sh build/$(VOS)-asan/animula-vm

ubsan:
	$(MAKE) SUFFIX=-ubsan CC=clang \
	  CFLAGS="-O1 -g -fsanitize=undefined,integer -fno-sanitize-recover=all"
	$(call CORPUS,build/$(VOS)-ubsan/animula-vm)
	tests/run-kernel.sh build/$(VOS)-ubsan/animula-vm

# ---------------------------------------------------------------- fuzz
FUZZ_FLAGS := -O1 -g -fsanitize=fuzzer,address,undefined -std=gnu11 $(SEMFLAGS)
fuzz: build/fuzz/fuzz_lef
build/fuzz/fuzz_lef: tests/fuzz/fuzz_lef.c $(CORE_SRC) $(SBL_SRC) tests/fuzz/vos_fuzz.c
	@mkdir -p $(dir $@)
	clang $(FUZZ_FLAGS) $(SBL_INC) -o $@ $^

fuzz-run: fuzz
	@mkdir -p build/fuzz/corpus
	cp tests/corpus/*.lef build/fuzz/corpus/ 2>/dev/null || true
	build/fuzz/fuzz_lef -max_total_time=$(or $(SECONDS),60) build/fuzz/corpus

# ---------------------------------------------------------------- formal
# formal verification; progress is shown on a terminal, see verify/README.md
verify:
	verify/run.sh all

verify-slow:
	verify/run.sh slow

eva:
	verify/run.sh eva

# record the current Eva alarms as accepted; commit verify/baseline/ only
# after triage shows the remaining ones are false alarms or known issues
eva-baseline:
	verify/run.sh --baseline eva

cbmc:
	verify/run.sh cbmc

# ---------------------------------------------------------------- kernel
KDIR ?= /lib/modules/$(shell uname -r)/build
kmod:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/vos/boom ANIMULA_ROOT=$(CURDIR) \
	  $(if $(BOOM_KEYS),BOOM_KEYS=$(BOOM_KEYS)) modules

kmod-clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/vos/boom clean

# ---------------------------------------------------------------- style
hooks:
	git config core.hooksPath tools/git-hooks

format:
	git ls-files -z -- '*.c' '*.h' ':!:sonicboom-lite' \
	  | xargs -0 clang-format --style=file -i

clean:
	rm -rf build

.PHONY: all prim-table test test-switch asan ubsan fuzz fuzz-run verify verify-slow eva eva-baseline cbmc \
        kmod kmod-clean clean hooks format laco-helpers
