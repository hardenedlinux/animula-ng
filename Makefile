# SPDX-License-Identifier: GPL-2.0-or-later
#
# animula-ng build.
#
#   make                    linux userland VM (build/linux/animula-vm; signatures off)
#   make ENABLE_SIG=1       enable SPHINCS+-BLAKE2s signature checks on non-boom VOS
#   make VOS=boom-um        boom layer simulated in userland (kernel tier + signatures)
#   make sign-tool          build offline signer (build/sign/animula-sign)
#   make boomctl            build zero-dependency kmod loader CLI (build/boomctl/boomctl)
#   make animula-cli        generate GNU Guile device CLI (build/animula-cli)
#   make test               run the laco corpus on linux and boom-um
#   make asan / ubsan       sanitizer builds + corpus
#   make fuzz               libFuzzer target for lef loading + verifier
#   make eva                Frama-C Eva on the core
#   make cbmc               CBMC bounded checks on the lef decoder
#   make writ               Writ + Z3 state-machine proofs for Alonzo lifecycle and link protocol
#   make kmod KDIR=...      Linux kernel module (vos/boom; warns if built unsigned)
#   make kmod-key           generate a local keypair under build/keys/
#   make release ...        build signed-enforcing animula_boom.ko & sign LEFS (run bare for help)
#   make alonzo             build Alonzo Zephyr firmware (build/alonzo/firmware-$(ALONZO_GC))
#   make alonzo-bootloader  build Alonzo Maker Bootloader (build/alonzo/bootloader)
#   make alonzo-ble         build FR8016HA BLE GATT bridge (firmware/fr8016/FR801xH-SDK)
#   make flash              flash Alonzo firmware via USB DFU (alias: alonzo-flash)
#   make alonzo-flash-bootloader  flash Alonzo bootloader via USB DFU
#   make alonzo-flash-all   flash Alonzo bootloader + firmware via USB DFU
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
# Read-only sonicboom-lite model inference helpers (primitives 145..149).
# Disable with ENABLE_MODEL=0 for minimal MCU builds.
ENABLE_MODEL ?= 1

PROFILE ?=
PROFILE_DEF :=
ifeq ($(PROFILE),rt)
PROFILE_DEF := -DAN_PROFILE_RT
else ifeq ($(PROFILE),mcu)
PROFILE_DEF := -DAN_PROFILE_MCU
else ifeq ($(PROFILE),full)
PROFILE_DEF := -DAN_PROFILE_FULL
endif

# Same semantic switches as the kernel, on every layer.
SEMFLAGS := -fno-strict-overflow -fno-strict-aliasing
WARN     := -Wall -Wextra -Werror -Wconversion -Wsign-conversion \
            -Wshadow -Wstrict-prototypes -Wmissing-prototypes
CFLAGS   ?= -O2 -g
CFLAGS   += -std=gnu11 $(SEMFLAGS) $(WARN) $(DISPATCH) $(PROFILE_DEF)

CORE_SRC := core/heap.c core/verify.c core/interp.c core/prim.c core/print.c \
            core/learn.c core/csexp.c core/event.c core/port.c
SIG_DEF  :=
ifeq ($(ENABLE_SIG),1)
CORE_SRC += core/sig.c
SIG_DEF  := -DAN_SIG
endif
MODEL_DEF :=
# sonicboom-lite (submodule): only what the VM calls
SBL_SRC  := sonicboom-lite/src/learn.c sonicboom-lite/src/blake2s.c
ifeq ($(ENABLE_MODEL),1)
CORE_SRC += core/model.c
MODEL_DEF := -DAN_MODEL
SBL_SRC  += sonicboom-lite/src/sbl.c sonicboom-lite/src/plan.c \
            sonicboom-lite/src/kern_scalar.c sonicboom-lite/src/spx_b2s.c
endif
SBL_INC  := -Isonicboom-lite/include -Isonicboom-lite/src

# GC backend: mas (default classic mark-and-sweep) or obg (experimental OBG-NG).
GC ?= mas
GC_DEF :=
ifeq ($(GC),obg)
GC_DEF += -DAN_GC_OBG
endif
ifdef AN_HDR_SIZE_BITS
GC_DEF += -DAN_HDR_SIZE_BITS=$(AN_HDR_SIZE_BITS)u
endif

ENABLE_TLS ?= auto
TLS_DEF    :=
TLS_LIBS   :=
AN_FEAT_LIBM ?= 1
MATH_LIBS  :=
MATH_DEF   :=
ifeq ($(AN_FEAT_LIBM),0)
MATH_DEF   := -DAN_FEAT_LIBM=0
endif
ifeq ($(VOS),linux)
ifneq ($(AN_FEAT_LIBM),0)
MATH_LIBS  := -lm
endif
ifneq ($(ENABLE_TLS),0)
ifeq ($(wildcard /usr/include/mbedtls/ssl.h),/usr/include/mbedtls/ssl.h)
TLS_DEF    := -DAN_TLS_MBEDTLS
TLS_LIBS   := -lmbedtls -lmbedx509 -lmbedcrypto
else ifeq ($(wildcard /usr/include/openssl/ssl.h),/usr/include/openssl/ssl.h)
TLS_DEF    := -DAN_TLS_OPENSSL
TLS_LIBS   := -lssl -lcrypto
endif
endif
VOS_SRC  := vos/linux/vos_linux.c
VOS_DEF  := $(SIG_DEF) $(MODEL_DEF) $(GC_DEF) $(TLS_DEF) $(MATH_DEF)
CORPUS    = tests/run-corpus.sh $(1) full
else ifeq ($(VOS),boom-um)
VOS_SRC  := vos/boom-um/vos_boom_um.c vos/boom/boom_pool.c
VOS_DEF  := -DAN_KERNEL -DAN_VOS_BOOM_UM $(SIG_DEF) $(MODEL_DEF) $(GC_DEF)
CORPUS    = true
else
$(error unknown VOS '$(VOS)' (linux, boom-um; the module is 'make kmod'))
endif

OBJS := $(patsubst %.c,$(BUILD)/%.o,$(CORE_SRC) $(VOS_SRC) $(SBL_SRC) tools/animula-vm.c)
CORE_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(CORE_SRC) $(VOS_SRC) $(SBL_SRC))

SIGN_BIN := build/sign$(SUFFIX)/animula-sign
SIGN_SRC := core/sig.c core/heap.c vos/linux/vos_linux.c sonicboom-lite/src/blake2s.c tools/animula-sign.c
SIGN_OBJS := $(patsubst %.c,build/sign$(SUFFIX)/%.o,$(SIGN_SRC))

GUILE    ?= guile
BOOMCTL_BIN := build/boomctl$(SUFFIX)/boomctl
ANIMULA_CLI_BIN := build/animula-cli
ANIMULA_BLE_LIB := build/libanimula_ble.so

all: $(BUILD)/animula-vm

sign-tool: $(SIGN_BIN)

boomctl: $(BOOMCTL_BIN)

animula-ble-lib:
	@mkdir -p build
	@if pkg-config --exists dbus-1 2>/dev/null; then \
	  $(CC) -O2 -g -std=c11 -fPIC -shared $(WARN) \
	    $$(pkg-config --cflags dbus-1) \
	    tools/animula_ble.c -o $(ANIMULA_BLE_LIB) \
	    $$(pkg-config --libs dbus-1); \
	else \
	  echo "warning: libdbus-1 dev headers not found; building animula-cli without BLE FFI"; \
	fi

animula-cli: $(ANIMULA_CLI_BIN) animula-ble-lib

$(ANIMULA_CLI_BIN): tools/animula-cli.in
	@mkdir -p $(dir $@)
	@guile_bin="$$(command -v $(GUILE) | sed 's://*:/:g')"; \
	  [ -n "$$guile_bin" ] || { echo "error: $(GUILE) not found in PATH" >&2; exit 1; }; \
	  sed -e "s|@GUILE@|$$guile_bin|g" -e "s|@LIBDIR@|$(CURDIR)/build|g" $< > $@.tmp && chmod +x $@.tmp && mv $@.tmp $@

$(BUILD)/animula-vm: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(TLS_LIBS) $(MATH_LIBS)
	@if [ -x "$@" ]; then ./"$@" --info || true; fi

$(SIGN_BIN): $(SIGN_OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(TLS_LIBS) $(MATH_LIBS)

$(BOOMCTL_BIN): tools/boomctl.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<

build/sign$(SUFFIX)/sonicboom-lite/%.o: sonicboom-lite/%.c
	@mkdir -p $(dir $@)
	$(CC) $(subst -fsanitize=undefined$(comma)integer,-fsanitize=undefined,$(filter-out -Werror -Wconversion -Wsign-conversion -Wmissing-prototypes -Wstrict-prototypes -Wshadow -std=gnu11,$(CFLAGS))) -std=c11 $(SBL_INC) -c -o $@ $<

build/sign$(SUFFIX)/%.o: %.c core/an.h core/an_internal.h core/prim_table.h vos/vos.h vos/vos_types.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DAN_SIG $(SBL_INC) -c -o $@ $<

$(BUILD)/test-boom: $(CORE_OBJS) $(BUILD)/tests/test_boom.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

$(BUILD)/test-gc: $(CORE_OBJS) $(BUILD)/tests/test_gc_obg.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(TLS_LIBS) $(MATH_LIBS)

$(BUILD)/test-gc-hunt: $(CORE_OBJS) $(BUILD)/tests/test_gc_obg_hunt.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(TLS_LIBS) $(MATH_LIBS)

$(BUILD)/test-r7rs-prims: $(CORE_OBJS) $(BUILD)/tests/test_r7rs_prims.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(TLS_LIBS) $(MATH_LIBS)

$(BUILD)/bench-gc: $(CORE_OBJS) $(BUILD)/tests/bench_gc.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(TLS_LIBS) $(MATH_LIBS)

$(BUILD)/bench-gc-rt: $(CORE_OBJS) $(BUILD)/tests/bench_gc_obg_rt.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(TLS_LIBS) $(MATH_LIBS)

bench-gc:
	$(MAKE) build/linux/animula-vm build/linux/bench-gc
	$(MAKE) GC=obg SUFFIX=-obg build/linux-obg/animula-vm build/linux-obg/bench-gc
	sh tests/bench-gc.sh

bench-gc-rt:
	$(MAKE) build/linux/bench-gc-rt
	$(MAKE) GC=obg SUFFIX=-obg build/linux-obg/bench-gc-rt
	sh tests/bench-gc-rt.sh

bench-scheme:
	$(MAKE) build/linux/animula-vm
	$(MAKE) SUFFIX=-switch DISPATCH=-DAN_DISPATCH_SWITCH build/linux-switch/animula-vm
	$(MAKE) GC=obg SUFFIX=-obg build/linux-obg/animula-vm
	sh tests/bench-scheme.sh

$(BUILD)/%.o: %.c core/an.h core/an_internal.h core/prim_table.h core/heap_ms.c core/heap_obg.c vos/vos.h vos/vos_types.h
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
	test "$$($(BUILD)/animula-vm --heap=16384 --print-result tests/corpus/actor-main-result-gc.lef)" = "#x2a2a2a2a"
	tests/run-kernel.sh $(BUILD)/animula-vm
	$(MAKE) SUFFIX=-sig ENABLE_SIG=1
	tests/run-sig.sh build/linux-sig/animula-vm $(SIGN_BIN)
	$(MAKE) VOS=boom-um
	tests/run-kernel.sh build/boom-um/animula-vm
	tests/run-sig.sh build/boom-um/animula-vm $(SIGN_BIN)
	$(MAKE) VOS=boom-um build/boom-um/test-boom
	build/boom-um/test-boom
	$(MAKE) GC=obg SUFFIX=-obg build/linux-obg/animula-vm build/linux-obg/test-gc build/linux-obg/test-gc-hunt
	$(call CORPUS,build/linux-obg/animula-vm)
	test "$$(build/linux-obg/animula-vm --heap=16384 --print-result tests/corpus/actor-main-result-gc.lef)" = "#x2a2a2a2a"
	tests/run-kernel.sh build/linux-obg/animula-vm
	build/linux-obg/test-gc
	build/linux-obg/test-gc-hunt
	$(MAKE) build/linux/test-r7rs-prims
	build/linux/test-r7rs-prims
	$(MAKE) GC=obg SUFFIX=-obg build/linux-obg/test-r7rs-prims
	build/linux-obg/test-r7rs-prims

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
	$(MAKE) GC=obg SUFFIX=-obg-asan ENABLE_SIG=1 CC=clang \
	  CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
	  build/$(VOS)-obg-asan/test-gc build/$(VOS)-obg-asan/test-gc-hunt build/$(VOS)-obg-asan/test-r7rs-prims
	build/$(VOS)-obg-asan/test-gc
	build/$(VOS)-obg-asan/test-gc-hunt
	build/$(VOS)-obg-asan/test-r7rs-prims

ubsan:
	$(MAKE) SUFFIX=-ubsan ENABLE_SIG=1 CC=clang \
	  CFLAGS="-O1 -g -fsanitize=undefined,integer -fno-sanitize-recover=all" \
	  all sign-tool
	$(call CORPUS,build/$(VOS)-ubsan/animula-vm)
	tests/run-kernel.sh build/$(VOS)-ubsan/animula-vm
	tests/run-sig.sh build/$(VOS)-ubsan/animula-vm build/sign-ubsan/animula-sign
	$(MAKE) GC=obg SUFFIX=-obg-ubsan ENABLE_SIG=1 CC=clang \
	  CFLAGS="-O1 -g -fsanitize=undefined,integer -fno-sanitize-recover=all" \
	  build/$(VOS)-obg-ubsan/test-gc build/$(VOS)-obg-ubsan/test-gc-hunt build/$(VOS)-obg-ubsan/test-r7rs-prims
	build/$(VOS)-obg-ubsan/test-gc
	build/$(VOS)-obg-ubsan/test-gc-hunt
	build/$(VOS)-obg-ubsan/test-r7rs-prims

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

WRIT ?= writ
writ:
	$(WRIT) check verify/writ/alonzo-lifecycle.wir verify/writ/animula-link.wir verify/writ/animula-actor.wir verify/writ/animula-net.wir verify/writ/animula-file.wir verify/writ/animula-sdd.wir verify/writ/animula-pubsub.wir verify/writ/animula-obg.wir
	$(WRIT) verify verify/writ/alonzo-lifecycle.wir --summary
	$(WRIT) verify verify/writ/animula-link.wir --summary
	$(WRIT) verify verify/writ/animula-actor.wir --summary
	$(WRIT) verify verify/writ/animula-net.wir --summary
	$(WRIT) verify verify/writ/animula-file.wir --summary
	$(WRIT) verify verify/writ/animula-sdd.wir --summary
	$(WRIT) verify verify/writ/animula-pubsub.wir --summary
	$(WRIT) verify verify/writ/animula-obg.wir --summary

# ---------------------------------------------------------------- kernel
KDIR ?= /lib/modules/$(shell uname -r)/build
kmod:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/vos/boom ANIMULA_ROOT=$(CURDIR) GC=$(GC) \
	  $(if $(AN_HDR_SIZE_BITS),AN_HDR_SIZE_BITS=$(AN_HDR_SIZE_BITS)) \
	  $(if $(BOOM_KEYS),BOOM_KEYS=$(BOOM_KEYS)) modules
	@if [ -z "$(BOOM_KEYS)" ]; then \
	  echo ""; \
	  echo "WARNING: vos/boom/animula_boom.ko built WITHOUT embedded trusted keys (sig_enforce=0)."; \
	  echo "         Fine for local development; before release, run:"; \
	  echo "           make release SIGN_KEY=/path/to/boom.sk PUB_KEY=/path/to/boom.pk LEFS=\"policy.lef\""; \
	  echo "         or run 'make release' with no arguments for full usage help."; \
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

define RELEASE_HELP
Usage:
  make release SIGN_KEY=<path.sk> PUB_KEY=<path.pk> LEFS="a.lef [b.lef ...]"
  make release GEN_KEY=1 LEFS="a.lef [b.lef ...]" [KEY_DIR=build/keys]
  make release PUB_KEY=<path.pk> KMOD_ONLY=1
  make release BOOM_KEYS=<abs/path/boom_keys.h> KMOD_ONLY=1

Parameters:
  SIGN_KEY=<file>    SPHINCS+-BLAKE2s-128s secret key (64 B) for signing LEFS
  PUB_KEY=<file>     matching public key (32 B) embedded into animula_boom.ko
  BOOM_KEYS=<file>   pre-generated C key header (alternative to PUB_KEY)
  GEN_KEY=1          generate (or reuse) keypair in KEY_DIR (default: build/keys)
  KEY_DIR=<dir>      directory for generated keys/headers (default: build/keys)
  LEFS="f1 f2 ..."   .lef files to sign (outputs <name>.signed.lef)
  KMOD_ONLY=1        build only sig_enforce=1 animula_boom.ko without signing LEFS
  KDIR=<dir>         kernel build dir (default: /lib/modules/$$(uname -r)/build)

Examples:
  # First-time release (auto-generate keypair under build/keys/ and sign):
  make release GEN_KEY=1 LEFS="policy.lef"

  # Production release using an offline keypair:
  make release SIGN_KEY=/secure/boom.sk PUB_KEY=/secure/boom.pk LEFS="a.lef b.lef"

  # Build only the signature-enforcing module from a public key:
  make release PUB_KEY=/secure/boom.pk KMOD_ONLY=1
endef
export RELEASE_HELP

release-help:
	@printf '%s\n' "$$RELEASE_HELP"

# Release build for animula-boom: validates required key/LEFS parameters (prints
# help if omitted), embeds the public key into animula_boom.ko (sig_enforce=1),
# and signs every .lef listed in LEFS.
release:
	@set -e; \
	err=""; \
	sk="$(SIGN_KEY)"; pk="$(PUB_KEY)"; hdr="$(BOOM_KEYS)"; \
	gen="$(GEN_KEY)"; lefs="$(strip $(LEFS))"; kmod_only="$(KMOD_ONLY)"; \
	if [ -z "$$sk" ] && [ -z "$$pk" ] && [ -z "$$hdr" ] && [ "$$gen" != "1" ]; then \
	  err="missing key parameters (set SIGN_KEY+PUB_KEY, PUB_KEY, BOOM_KEYS, or GEN_KEY=1)"; \
	elif [ -z "$$lefs" ] && [ "$$kmod_only" != "1" ]; then \
	  err="missing LEFS=\"...\" (or pass KMOD_ONLY=1 to build only animula_boom.ko)"; \
	elif [ "$$gen" != "1" ] && [ -n "$$lefs" ] && [ -z "$$sk" ]; then \
	  err="SIGN_KEY=<path.sk> is required to sign LEFS (or pass GEN_KEY=1)"; \
	elif [ "$$gen" != "1" ] && [ -z "$$hdr" ] && [ -z "$$pk" ]; then \
	  err="PUB_KEY=<path.pk> or BOOM_KEYS=<header> is required to embed trusted keys"; \
	fi; \
	if [ -n "$$err" ]; then \
	  echo "release: $$err" >&2; \
	  echo "" >&2; \
	  printf '%s\n' "$$RELEASE_HELP" >&2; \
	  exit 2; \
	fi; \
	$(MAKE) sign-tool; \
	mkdir -p "$(KEY_DIR)"; \
	if [ "$$gen" = "1" ]; then \
	  sk="$(KEY_DIR)/boom.sk"; pk="$(KEY_DIR)/boom.pk"; \
	  if [ ! -f "$$sk" ] || [ ! -f "$$pk" ]; then \
	    "$(SIGN_BIN)" keygen "$$sk" "$$pk"; \
	  else \
	    echo "release: using existing keypair $$sk / $$pk"; \
	  fi; \
	fi; \
	if [ -n "$$sk" ] && [ ! -f "$$sk" ]; then \
	  echo "release: SIGN_KEY not found: $$sk" >&2; \
	  printf '\n%s\n' "$$RELEASE_HELP" >&2; exit 2; \
	fi; \
	if [ -n "$$pk" ] && [ ! -f "$$pk" ]; then \
	  echo "release: PUB_KEY not found: $$pk" >&2; \
	  printf '\n%s\n' "$$RELEASE_HELP" >&2; exit 2; \
	fi; \
	for f in $$lefs; do \
	  if [ ! -f "$$f" ]; then \
	    echo "release: LEF file not found: $$f" >&2; \
	    printf '\n%s\n' "$$RELEASE_HELP" >&2; exit 2; \
	  fi; \
	done; \
	if [ -z "$$hdr" ]; then \
	  case "$(KEY_DIR)" in \
	    /*) hdr="$(KEY_DIR)/boom_keys.h" ;; \
	    *)  hdr="$(CURDIR)/$(KEY_DIR)/boom_keys.h" ;; \
	  esac; \
	  "$(SIGN_BIN)" pubkey-c "$$pk" > "$$hdr"; \
	else \
	  case "$$hdr" in \
	    /*) ;; \
	    *)  hdr="$(CURDIR)/$$hdr" ;; \
	  esac; \
	  if [ ! -f "$$hdr" ]; then \
	    echo "release: BOOM_KEYS header not found: $$hdr" >&2; \
	    printf '\n%s\n' "$$RELEASE_HELP" >&2; exit 2; \
	  fi; \
	fi; \
	$(MAKE) kmod KDIR="$(KDIR)" BOOM_KEYS="$$hdr"; \
	for f in $$lefs; do \
	  out="$${f%.lef}.signed.lef"; \
	  "$(SIGN_BIN)" sign "$$sk" "$$f" "$$out"; \
	  [ -n "$$pk" ] && [ -f "$$pk" ] && "$(SIGN_BIN)" verify "$$pk" "$$out" >/dev/null; \
	  echo "release: signed $$f -> $$out"; \
	done; \
	echo ""; \
	echo "release ready: vos/boom/animula_boom.ko (sig_enforce=1, keys: $$hdr)"; \
	if [ -n "$$sk" ]; then \
	  echo "  signing key: $$sk (keep offline; do not ship or commit)"; \
	fi

kmod-clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/vos/boom clean

# ---------------------------------------------------------------- alonzo
WEST           ?= west
ALONZO_BOARD   ?= animula_alonzo
ALONZO_GC      ?= obg
ALONZO_BUILD   ?= build/alonzo
DFU_UTIL       ?= sudo dfu-util
DFU_ID         ?= 0483:df11
DFU_ALT        ?= 0
DFU_BOOT_ADDR  ?= 0x08000000
DFU_APP_ADDR   ?= 0x08020000

ifeq ($(ALONZO_GC),obg)
ALONZO_GC_CONF := -DCONFIG_ANIMULA_GC_OBG=y
else ifeq ($(ALONZO_GC),mas)
ALONZO_GC_CONF := -DCONFIG_ANIMULA_GC_OBG=n
else
$(error unknown ALONZO_GC '$(ALONZO_GC)' (expected 'obg' or 'mas'))
endif

ALONZO_BOOT_DIR := $(ALONZO_BUILD)/bootloader
ALONZO_APP_DIR  := $(ALONZO_BUILD)/firmware-$(ALONZO_GC)
ALONZO_BOOT_BIN := $(ALONZO_BOOT_DIR)/zephyr/zephyr.bin
ALONZO_APP_BIN  := $(ALONZO_APP_DIR)/zephyr/zephyr.bin

alonzo-bootloader:
	$(WEST) build -b $(ALONZO_BOARD) -d $(ALONZO_BOOT_DIR) bootloader

alonzo:
	$(WEST) build -b $(ALONZO_BOARD) -d $(ALONZO_APP_DIR) firmware/alonzo -- $(ALONZO_GC_CONF)

FR801XH_SDK ?= $(CURDIR)/firmware/fr8016/FR801xH-SDK

alonzo-ble:
	@if [ ! -f "$(FR801XH_SDK)/components/ble/library/libfr8010h_stack.a" ]; then \
	  echo "error: FR801xH-SDK missing at $(FR801XH_SDK) (run 'git submodule update --init firmware/fr8016/FR801xH-SDK' or pass FR801XH_SDK=...)" >&2; \
	  exit 1; \
	fi
	$(MAKE) -C firmware/fr8016 FR801XH_SDK="$(FR801XH_SDK)" \
	  OUTPUT_DIRECTORY="$(CURDIR)/$(ALONZO_BUILD)/ble" \
	  $(if $(GNU_INSTALL_ROOT),GNU_INSTALL_ROOT="$(GNU_INSTALL_ROOT)") \
	  $(if $(GNU_PREFIX),GNU_PREFIX="$(GNU_PREFIX)")

flash: alonzo-flash

alonzo-flash:
	@if [ ! -f "$(ALONZO_APP_BIN)" ]; then \
	  echo "error: $(ALONZO_APP_BIN) not found (run 'make alonzo' first)" >&2; \
	  exit 1; \
	fi
	$(DFU_UTIL) -d $(DFU_ID) -a $(DFU_ALT) -s $(DFU_APP_ADDR):leave -D "$(ALONZO_APP_BIN)"

alonzo-flash-bootloader:
	@if [ ! -f "$(ALONZO_BOOT_BIN)" ]; then \
	  echo "error: $(ALONZO_BOOT_BIN) not found (run 'make alonzo-bootloader' first)" >&2; \
	  exit 1; \
	fi
	$(DFU_UTIL) -d $(DFU_ID) -a $(DFU_ALT) -s $(DFU_BOOT_ADDR):leave -D "$(ALONZO_BOOT_BIN)"

alonzo-flash-all:
	@if [ ! -f "$(ALONZO_BOOT_BIN)" ]; then \
	  echo "error: $(ALONZO_BOOT_BIN) not found (run 'make alonzo-bootloader' first)" >&2; \
	  exit 1; \
	fi
	@if [ ! -f "$(ALONZO_APP_BIN)" ]; then \
	  echo "error: $(ALONZO_APP_BIN) not found (run 'make alonzo' first)" >&2; \
	  exit 1; \
	fi
	$(DFU_UTIL) -d $(DFU_ID) -a $(DFU_ALT) -s $(DFU_BOOT_ADDR) -D "$(ALONZO_BOOT_BIN)"
	$(DFU_UTIL) -d $(DFU_ID) -a $(DFU_ALT) -s $(DFU_APP_ADDR):leave -D "$(ALONZO_APP_BIN)"

# ---------------------------------------------------------------- style
hooks:
	git config core.hooksPath tools/git-hooks

format:
	git ls-files -z -- '*.c' '*.h' ':!:sonicboom-lite' ':!:firmware/fr8016/FR801xH-SDK' \
	  | xargs -0 clang-format --style=file -i

clean:
	rm -rf build

.PHONY: all sign-tool boomctl animula-cli animula-ble-lib prim-table test test-switch asan ubsan fuzz fuzz-run verify verify-slow eva eva-baseline cbmc writ \
        kmod kmod-key release release-help kmod-clean \
        alonzo-bootloader alonzo alonzo-ble flash alonzo-flash alonzo-flash-bootloader alonzo-flash-all \
        clean hooks format laco-helpers
