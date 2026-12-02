# SPDX-License-Identifier: GPL-2.0-or-later
#
# animula-ng build.
#
#   make                    linux userland VM (build/linux/animula-vm; signatures off)
#   make ENABLE_SIG=1       enable SPHINCS+-BLAKE2s signature checks on non-boom VOS
#   make VOS=boom-um        boom layer simulated in userland (kernel tier + signatures)
#   make sign-tool          build offline signer (build/sign/animula-sign)
#   make test               run the laco corpus on linux and boom-um
#   make asan / ubsan       sanitizer builds + corpus
#   make fuzz               libFuzzer target for lef loading + verifier
#   make eva                Frama-C Eva on the core
#   make cbmc               CBMC bounded checks on the lef decoder
#   make kmod KDIR=...      Linux kernel module (vos/boom; warns if built unsigned)
#   make kmod-key           generate a local keypair under build/keys/
#   make release [LEFS=...] build signed-enforcing animula_boom.ko and sign LEFS
#   make prim-table         regenerate core/prim_table.h from the spec
#   make hooks              use tools/git-hooks (pre-commit clang-format)
#   make format             clang-format every C source (not the submodule)
#   make clean

VOS      ?= linux
CC       ?= cc
BUILD    ?= build/$(VOS)$(SUFFIX)
DISPATCH ?=
KEY_DIR  ?= build/keys

# Signatures: always compiled into boom/boom-um; opt-in (ENABLE_SIG=1) on
# maker / standard VOS builds so small MCU / IoT targets carry zero extra code.
ifeq ($(VOS),boom-um)
ENABLE_SIG ?= 1
else
ENABLE_SIG ?= 0
endif

# Same semantic switches as the kernel, on every layer.
SEMFLAGS := -fno-strict-overflow -fno-strict-aliasing
WARN     := -Wall -Wextra -Werror -Wconversion -Wsign-conversion \
            -Wshadow -Wstrict-prototypes -Wmissing-prototypes
CFLAGS   ?= -O2 -g
CFLAGS   += -std=gnu11 $(SEMFLAGS) $(WARN) $(DISPATCH)

CORE_SRC := core/heap.c core/verify.c core/interp.c core/prim.c core/print.c \
            core/learn.c core/csexp.c
SIG_DEF  :=
ifeq ($(ENABLE_SIG),1)
CORE_SRC += core/sig.c
SIG_DEF  := -DAN_SIG
endif
# sonicboom-lite (submodule): only what the VM calls
SBL_SRC  := sonicboom-lite/src/learn.c sonicboom-lite/src/blake2s.c
SBL_INC  := -Isonicboom-lite/include -Isonicboom-lite/src

ifeq ($(VOS),linux)
VOS_SRC  := vos/linux/vos_linux.c
VOS_DEF  := $(SIG_DEF)
CORPUS    = tests/run-corpus.sh $(1) full
else ifeq ($(VOS),boom-um)
VOS_SRC  := vos/boom-um/vos_boom_um.c vos/boom/boom_pool.c
VOS_DEF  := -DAN_KERNEL -DAN_VOS_BOOM_UM $(SIG_DEF)
CORPUS    = true
else
$(error unknown VOS '$(VOS)' (linux, boom-um; the module is 'make kmod'))
endif

OBJS := $(patsubst %.c,$(BUILD)/%.o,$(CORE_SRC) $(VOS_SRC) $(SBL_SRC) tools/animula-vm.c)
CORE_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(CORE_SRC) $(VOS_SRC) $(SBL_SRC))

SIGN_BIN := build/sign$(SUFFIX)/animula-sign
SIGN_SRC := core/sig.c core/heap.c vos/linux/vos_linux.c sonicboom-lite/src/blake2s.c tools/animula-sign.c
SIGN_OBJS := $(patsubst %.c,build/sign$(SUFFIX)/%.o,$(SIGN_SRC))

all: $(BUILD)/animula-vm

sign-tool: $(SIGN_BIN)

$(BUILD)/animula-vm: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

$(SIGN_BIN): $(SIGN_OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

build/sign$(SUFFIX)/sonicboom-lite/%.o: sonicboom-lite/%.c
	@mkdir -p $(dir $@)
	$(CC) $(subst -fsanitize=undefined$(comma)integer,-fsanitize=undefined,$(filter-out -Werror -Wconversion -Wsign-conversion -Wmissing-prototypes -Wstrict-prototypes -Wshadow -std=gnu11,$(CFLAGS))) -std=c11 $(SBL_INC) -c -o $@ $<

build/sign$(SUFFIX)/%.o: %.c core/an.h core/an_internal.h core/prim_table.h vos/vos.h vos/vos_types.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DAN_SIG $(SBL_INC) -c -o $@ $<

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
test: all sign-tool
	tests/run-corpus.sh $(BUILD)/animula-vm full
	tests/run-kernel.sh $(BUILD)/animula-vm
	$(MAKE) SUFFIX=-sig ENABLE_SIG=1
	tests/run-sig.sh build/linux-sig/animula-vm $(SIGN_BIN)
	$(MAKE) VOS=boom-um
	tests/run-kernel.sh build/boom-um/animula-vm
	tests/run-sig.sh build/boom-um/animula-vm $(SIGN_BIN)
	$(MAKE) VOS=boom-um build/boom-um/test-boom
	build/boom-um/test-boom

test-switch:
	$(MAKE) SUFFIX=-switch DISPATCH=-DAN_DISPATCH_SWITCH
	$(call CORPUS,build/$(VOS)-switch/animula-vm)
	tests/run-kernel.sh build/$(VOS)-switch/animula-vm

asan:
	$(MAKE) SUFFIX=-asan ENABLE_SIG=1 CC=clang \
	  CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
	  all sign-tool
	$(call CORPUS,build/$(VOS)-asan/animula-vm)
	tests/run-kernel.sh build/$(VOS)-asan/animula-vm
	tests/run-sig.sh build/$(VOS)-asan/animula-vm build/sign-asan/animula-sign

ubsan:
	$(MAKE) SUFFIX=-ubsan ENABLE_SIG=1 CC=clang \
	  CFLAGS="-O1 -g -fsanitize=undefined,integer -fno-sanitize-recover=all" \
	  all sign-tool
	$(call CORPUS,build/$(VOS)-ubsan/animula-vm)
	tests/run-kernel.sh build/$(VOS)-ubsan/animula-vm
	tests/run-sig.sh build/$(VOS)-ubsan/animula-vm build/sign-ubsan/animula-sign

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
	@if [ -z "$(BOOM_KEYS)" ]; then \
	  echo ""; \
	  echo "WARNING: vos/boom/animula_boom.ko built WITHOUT embedded trusted keys (sig_enforce=0)."; \
	  echo "         Fine for local development; before release, run:"; \
	  echo "           make release [LEFS=\"policy.lef ...\"]"; \
	  echo "         or pass BOOM_KEYS=/abs/path/to/boom_keys.h to make kmod."; \
	fi

kmod-key: sign-tool
	@mkdir -p "$(KEY_DIR)"
	@if [ ! -f "$(KEY_DIR)/boom.sk" ] || [ ! -f "$(KEY_DIR)/boom.pk" ]; then \
	  "$(SIGN_BIN)" keygen "$(KEY_DIR)/boom.sk" "$(KEY_DIR)/boom.pk"; \
	else \
	  echo "using existing keypair in $(KEY_DIR)/boom.{sk,pk}"; \
	fi
	@"$(SIGN_BIN)" pubkey-c "$(KEY_DIR)/boom.pk" > "$(KEY_DIR)/boom_keys.h"
	@echo "wrote $(KEY_DIR)/boom_keys.h (keep $(KEY_DIR)/boom.sk offline!)"

# Release build for animula-boom: ensures a signing keypair exists (or uses
# SIGN_KEY/PUB_KEY), embeds the public key into animula_boom.ko (sig_enforce=1
# by default), and signs any .lef files listed in LEFS="...".
release: sign-tool
	@set -e; \
	mkdir -p "$(KEY_DIR)"; \
	sk="$(SIGN_KEY)"; pk="$(PUB_KEY)"; hdr="$(BOOM_KEYS)"; \
	if [ -z "$$sk" ] && [ -z "$$pk" ]; then \
	  sk="$(KEY_DIR)/boom.sk"; pk="$(KEY_DIR)/boom.pk"; \
	  if [ ! -f "$$sk" ] || [ ! -f "$$pk" ]; then \
	    "$(SIGN_BIN)" keygen "$$sk" "$$pk"; \
	  else \
	    echo "release: using existing keypair $$sk / $$pk"; \
	  fi; \
	fi; \
	if [ -z "$$hdr" ]; then \
	  if [ -z "$$pk" ] || [ ! -f "$$pk" ]; then \
	    echo "release: set PUB_KEY=/path/to/key.pk (or omit SIGN_KEY/PUB_KEY)" >&2; \
	    exit 1; \
	  fi; \
	  case "$(KEY_DIR)" in \
	    /*) hdr="$(KEY_DIR)/boom_keys.h" ;; \
	    *)  hdr="$(CURDIR)/$(KEY_DIR)/boom_keys.h" ;; \
	  esac; \
	  "$(SIGN_BIN)" pubkey-c "$$pk" > "$$hdr"; \
	fi; \
	$(MAKE) kmod KDIR="$(KDIR)" BOOM_KEYS="$$hdr"; \
	for f in $(LEFS); do \
	  if [ -z "$$sk" ] || [ ! -f "$$sk" ]; then \
	    echo "release: SIGN_KEY required to sign $$f" >&2; exit 1; \
	  fi; \
	  out="$${f%.lef}.signed.lef"; \
	  "$(SIGN_BIN)" sign "$$sk" "$$f" "$$out"; \
	  [ -n "$$pk" ] && [ -f "$$pk" ] && "$(SIGN_BIN)" verify "$$pk" "$$out" >/dev/null; \
	  echo "release: signed $$f -> $$out"; \
	done; \
	echo ""; \
	echo "release ready: vos/boom/animula_boom.ko (sig_enforce=1, keys: $$hdr)"; \
	[ -n "$$sk" ] && echo "  signing key: $$sk (keep offline; do not ship or commit)"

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

.PHONY: all sign-tool prim-table test test-switch asan ubsan fuzz fuzz-run verify verify-slow eva eva-baseline cbmc \
        kmod kmod-key release kmod-clean clean hooks format laco-helpers
