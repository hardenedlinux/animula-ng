/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2026-2027
 *     "Mu Lei" known as "NalaGinrut" <roy@hardenedlinux.org>
 *
 * Animula-NG is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published
 * by the Free Software Foundation, either version 2 of the License,
 * or (at your option) any later version.
 *
 * Animula-NG is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
/*
 * animula-ng core: shared definitions.
 *
 * Coding rules for everything under core/ (see doc/coding-rules.md):
 *   no function pointers, no recursion, every loop bounded, no unions for
 *   type punning, no VLAs, fixed-width integers only, no mutable globals,
 *   pointer arithmetic only on bounds-checked indices.
 *
 * Build switches:
 *   AN_KERNEL         kernel tier: no floating point, no display/IO
 *                     primitives, no higher-order primitives.  Set by the
 *                     boom layer.
 *   AN_DISPATCH_SWITCH  force switch dispatch (default when not GCC/Clang,
 *                     under Frama-C, or for wasm).  Otherwise the
 *                     interpreter uses a computed-goto jump table.
 */
#ifndef ANIMULA_AN_H
#define ANIMULA_AN_H

#include "../vos/vos.h"

#define AN_VERSION "0.0.1"

#if defined(AN_KERNEL)
#ifndef AN_PROFILE_KERNEL
#define AN_PROFILE_KERNEL 1
#endif
#endif

/* Orthogonal compile-time feature flags.  Profiles provide defaults; any
 * AN_FEAT_* flag may be overridden individually on the compiler command line.
 *   AN_PROFILE_KERNEL : Linux kernel module (minimal, no float/IO/bignum)
 *   AN_PROFILE_RT     : Hard real-time MCU (<= 10us GC, no bignum/float)
 *   AN_PROFILE_MCU    : General MCU (bignum, float, UTF-8, ports, read)
 *   AN_PROFILE_FULL   : Hosted Linux / high-RAM (default) */
#if defined(AN_PROFILE_KERNEL)
#ifndef AN_FEAT_BIGNUM
#define AN_FEAT_BIGNUM 0
#endif
#ifndef AN_FEAT_FLOAT
#define AN_FEAT_FLOAT 0
#endif
#ifndef AN_FEAT_COMPLEX
#define AN_FEAT_COMPLEX 0
#endif
#ifndef AN_FEAT_UTF8
#define AN_FEAT_UTF8 0
#endif
#ifndef AN_FEAT_PORTS
#define AN_FEAT_PORTS 0
#endif
#ifndef AN_FEAT_READ
#define AN_FEAT_READ 0
#endif
#ifndef AN_FEAT_TIME
#define AN_FEAT_TIME 0
#endif
#ifndef AN_FEAT_PROCESS_CONTEXT
#define AN_FEAT_PROCESS_CONTEXT 0
#endif
#ifndef AN_FEAT_EVAL_REPL
#define AN_FEAT_EVAL_REPL 0
#endif
#ifndef AN_FEAT_LIBM
#define AN_FEAT_LIBM 0
#endif
#elif defined(AN_PROFILE_RT)
#ifndef AN_FEAT_BIGNUM
#define AN_FEAT_BIGNUM 0
#endif
#ifndef AN_FEAT_FLOAT
#define AN_FEAT_FLOAT 0
#endif
#ifndef AN_FEAT_COMPLEX
#define AN_FEAT_COMPLEX 0
#endif
#ifndef AN_FEAT_UTF8
#define AN_FEAT_UTF8 1
#endif
#ifndef AN_FEAT_PORTS
#define AN_FEAT_PORTS 0
#endif
#ifndef AN_FEAT_READ
#define AN_FEAT_READ 0
#endif
#ifndef AN_FEAT_TIME
#define AN_FEAT_TIME 1
#endif
#ifndef AN_FEAT_PROCESS_CONTEXT
#define AN_FEAT_PROCESS_CONTEXT 0
#endif
#ifndef AN_FEAT_EVAL_REPL
#define AN_FEAT_EVAL_REPL 0
#endif
#ifndef AN_FEAT_LIBM
#define AN_FEAT_LIBM 0
#endif
#elif defined(AN_PROFILE_MCU)
#ifndef AN_FEAT_BIGNUM
#define AN_FEAT_BIGNUM 1
#endif
#ifndef AN_FEAT_FLOAT
#define AN_FEAT_FLOAT 1
#endif
#ifndef AN_FEAT_COMPLEX
#define AN_FEAT_COMPLEX 0
#endif
#ifndef AN_FEAT_UTF8
#define AN_FEAT_UTF8 1
#endif
#ifndef AN_FEAT_PORTS
#define AN_FEAT_PORTS 1
#endif
#ifndef AN_FEAT_READ
#define AN_FEAT_READ 1
#endif
#ifndef AN_FEAT_TIME
#define AN_FEAT_TIME 1
#endif
#ifndef AN_FEAT_PROCESS_CONTEXT
#define AN_FEAT_PROCESS_CONTEXT 0
#endif
#ifndef AN_FEAT_EVAL_REPL
#define AN_FEAT_EVAL_REPL 0
#endif
#ifndef AN_FEAT_LIBM
#define AN_FEAT_LIBM 0
#endif
#else /* AN_PROFILE_FULL (default) */
#ifndef AN_FEAT_BIGNUM
#define AN_FEAT_BIGNUM 1
#endif
#ifndef AN_FEAT_FLOAT
#define AN_FEAT_FLOAT 1
#endif
#ifndef AN_FEAT_COMPLEX
#define AN_FEAT_COMPLEX 1
#endif
#ifndef AN_FEAT_UTF8
#define AN_FEAT_UTF8 1
#endif
#ifndef AN_FEAT_PORTS
#define AN_FEAT_PORTS 1
#endif
#ifndef AN_FEAT_READ
#define AN_FEAT_READ 1
#endif
#ifndef AN_FEAT_TIME
#define AN_FEAT_TIME 1
#endif
#ifndef AN_FEAT_PROCESS_CONTEXT
#define AN_FEAT_PROCESS_CONTEXT 1
#endif
#ifndef AN_FEAT_EVAL_REPL
#define AN_FEAT_EVAL_REPL 0
#endif
#ifndef AN_FEAT_LIBM
#define AN_FEAT_LIBM 1
#endif
#endif

#if !AN_FEAT_FLOAT && !defined(AN_NO_FLOAT)
#define AN_NO_FLOAT 1
#endif

#if defined(__FRAMAC__) || defined(__CPROVER__) || !defined(__GNUC__)
#ifndef AN_DISPATCH_SWITCH
#define AN_DISPATCH_SWITCH 1
#endif
#endif

#if defined(__GNUC__)
#define AN_NOINLINE __attribute__ ((noinline))
#else
#define AN_NOINLINE
#endif

/* ------------------------------------------------------------------ */
/* Limits                                                               */
/* ------------------------------------------------------------------ */

#define AN_MAX_ARGC 63u     /* 6-bit PRELUDE field */
#define AN_MAX_PENDING 32u  /* nested preludes inside one function */
#define AN_MAX_CODE 65535u  /* bytes per segment (u16 jump targets) */
#define AN_MAX_INSNS 65000u /* IR instructions, all segments */
#ifndef AN_MAX_FUNCS
#define AN_MAX_FUNCS 4096u
#endif
#define AN_MAX_STACK 65000u /* slots (u16 frame fields) */
#define AN_FH 2u            /* frame header size in slots */
#define AN_MARK_STACK 128u
#define AN_TMP_ROOTS 8u
#define AN_PRINT_DEPTH 32u
#define AN_EQUAL_DEPTH 64u
#define AN_MAX_STR 4096u /* max length of any string literal */
#define AN_ERRMSG 96u
#define AN_MAX_LEARN (16u << 20) /* learning-state region bytes */
#define AN_MAX_LEARN_OBJS 256u   /* max declared learning objects per lef */

/* GC backend limits. Default GC is classic non-moving mark-sweep; opt in to
 * experimental OBG-NG real-time GC with -DAN_GC_OBG (make GC=obg). */
#if defined(AN_GC_OBG)
/* 16..20 payload-size bits (256 KB .. 4 MB max single object), configurable
 * 1 bit at a time by borrowing from the 4 reserved header bits. */
#ifndef AN_HDR_SIZE_BITS
#define AN_HDR_SIZE_BITS 16u
#endif
_Static_assert (AN_HDR_SIZE_BITS >= 16u && AN_HDR_SIZE_BITS <= 20u,
                "AN_HDR_SIZE_BITS must be in 16..20");
#define AN_HDR_RSV_BITS (20u - AN_HDR_SIZE_BITS)
#define AN_OBG_CLASSES 8u
#define AN_MAX_OBJ_WORDS ((1u << AN_HDR_SIZE_BITS) - 1u)
#define AN_MAX_OBJ_BYTES (AN_MAX_OBJ_WORDS << 2)
#define AN_GC_REM_CAP 128u
#define AN_GC_STEP_WORK 8u
#define AN_GC_MAJOR_EVERY 8u
#define AN_GC_TRIG_ALLOCS 64u
#define AN_SCRATCH_PROMOTE_CAP 48u
#else
#define AN_MAX_OBJ_WORDS 0x00FFFFFFu
#define AN_MAX_OBJ_BYTES (AN_MAX_OBJ_WORDS << 2)
#endif

/* ------------------------------------------------------------------ */
/* Status codes.  The core never aborts: every failure is a status.      */
/* ------------------------------------------------------------------ */

typedef enum an_status
{
  AN_OK = 0,
  AN_HALT,     /* normal end of program */
  AN_E_FORMAT, /* malformed lef */
  AN_E_SIG,    /* missing or invalid lef signature */
  AN_E_VERIFY, /* bytecode rejected by the verifier */
  AN_E_NOMEM,  /* load-time allocation failed */
  AN_E_HEAP,   /* heap exhausted after GC */
  AN_E_STACK,  /* stack capacity exceeded */
  AN_E_DEPTH,  /* call depth limit */
  AN_E_BUDGET, /* instruction budget exhausted */
  AN_E_TYPE,   /* wrong argument type */
  AN_E_RANGE,  /* index / value out of range */
  AN_E_ARITY,  /* argument count mismatch */
  AN_E_DIVZERO,
  AN_E_OVERFLOW,    /* integer overflow (no bignum yet) */
  AN_E_RAISE,       /* uncaught or non-continuable raise */
  AN_E_UNSUPPORTED, /* primitive not available in this build */
  AN_E_INTERNAL     /* invariant broken: a core bug */
} an_status;

typedef enum an_tier
{
  AN_TIER_FULL = 0,
  AN_TIER_KERNEL = 1,
  AN_TIER_RT = 2,
  AN_TIER_MCU = 3
} an_tier;

/* ------------------------------------------------------------------ */
/* Objects                                                              */
/* ------------------------------------------------------------------ */

/* Type tags.  Values are the Animula object encoding (object.h); bytecode
 * general-object literals carry these numbers. */
enum
{
  AN_T_INT = 0,
  AN_T_KEYWORD = 2,
  AN_T_PAIR = 3,
  AN_T_SYMBOL = 4,
  AN_T_VECTOR = 5,
  AN_T_LIST = 7,   /* literal encoding only; built as pairs */
  AN_T_STRING = 8, /* immutable, lives in the lef body */
  AN_T_PROC = 9,
  AN_T_PRIM = 10,
  AN_T_CLOSURE = 11,
  AN_T_CLOSURE_STACK = 12, /* literal encoding only; rejected */
  AN_T_REAL = 13,
  AN_T_RAT_POS = 14,
  AN_T_RAT_NEG = 15,
  AN_T_CPX = 16,
  AN_T_CPX_INEXACT = 17,
  AN_T_MSTRING = 18,
  AN_T_CHAR = 20,
  AN_T_BV = 21, /* immutable, lives in the lef body */
  AN_T_MBV = 22,
  AN_T_HANDLE = 23,  /* opaque learning-state handle */
  AN_T_ERROR = 24,   /* error object: heap vector (message irritants) */
  AN_T_VALUES = 25,  /* two or more values: v = their list (a pair) */
  AN_T_VALUES0 = 26, /* zero values */
  AN_T_BIGNUM = 27,  /* exact arbitrary-precision integer (pointer-free) */
  AN_T_PORT = 28,    /* unified R7RS port: 4-slot heap vector */
  AN_T_EOF = 29,     /* end-of-file singleton */
  AN_T_DSYM = 30,    /* heap-interned dynamic symbol (AN_HK_BYTES) */
  /* internal, never visible to programs */
  AN_T_FRAME = 48,
  AN_T_FRAME2 = 49,
  AN_T_BOOL = 61,
  AN_T_NULL = 62,
  AN_T_NONE = 63
};

/*
 * One stack slot / one value.  8 bytes on every target.
 *   t: type tag
 *   f: per-type flag (frame kind for AN_T_FRAME)
 *   x: per-type 16-bit field (procedure arity|opt<<8, literal length, ...)
 *   v: 32-bit payload (immediate value, heap reference, body offset, ...)
 * Heap references are word indices into the VM heap, never pointers.
 */
typedef struct an_obj
{
  uint8_t t;
  uint8_t f;
  uint16_t x;
  uint32_t v;
} an_obj;

/* ------------------------------------------------------------------ */
/* Internal representation (IR), produced by the verifier               */
/* ------------------------------------------------------------------ */

/* One IR instruction = op:8 | a:8 | b:16.  IR index i corresponds to the
 * i-th decoded bytecode instruction, so jump targets map 1:1. */
#define AN_IR(op, a, b) \
  ((uint32_t)(op) | ((uint32_t)(a) << 8) | ((uint32_t)(b) << 16))
#define AN_IR_OP(w) ((uint8_t)((w) & 0xFFu))
#define AN_IR_A(w) ((uint8_t)(((w) >> 8) & 0xFFu))
#define AN_IR_B(w) ((uint16_t)(((w) >> 16) & 0xFFFFu))

enum an_op
{
  OP_NOP = 0,     /* PRELUDE in tail mode, primitive `return' */
  OP_LOCAL,       /* b = offset */
  OP_LOCAL_SET,   /* b = offset */
  OP_FREE,        /* a = up, b = offset */
  OP_FREE_SET,    /* a = up, b = offset */
  OP_GLOBAL,      /* b = index */
  OP_GLOBAL_SET,  /* b = index; pushes NONE */
  OP_FRAME,       /* normal PRELUDE: push frame header; a = argc */
  OP_CALL_LOCAL,  /* a = argc, b = offset */
  OP_CALL_FREE,   /* a = argc, b = offset | up << 8 */
  OP_CALL_GLOBAL, /* a = argc, b = index */
  OP_CALL_FN,     /* a = argc, b = function index */
  OP_TCALL_LOCAL, /* tail variants: same operands */
  OP_TCALL_FREE,
  OP_TCALL_GLOBAL,
  OP_TCALL_FN,
  OP_JMP,     /* b = IR target */
  OP_FJMP,    /* b = IR target */
  OP_PRIM,    /* b = primitive number */
  OP_RET,     /* primitive `restore' */
  OP_POP,     /* primitive `pop' */
  OP_CLOSURE, /* a = arity << 4 | env size, b = function index */
  OP_FALSE,
  OP_TRUE,
  OP_NULL,
  OP_UNSPEC,
  OP_CHAR,    /* b = char */
  OP_SYMBOL,  /* pool[b] = body offset */
  OP_INT,     /* pool[b] = value */
  OP_STRING,  /* pool[b] = body offset */
  OP_KEYWORD, /* pool[b] = body offset */
  OP_PROC,    /* b = function index */
  OP_PRIMOBJ, /* b = primitive number */
  OP_PAIR,    /* pops 2 */
  OP_LIST,    /* b = n, pops n */
  OP_VECTOR,  /* b = n, pops n */
  OP_REAL,    /* pool[b] = IEEE bits */
  OP_RAT,     /* a = 1 if negative, pool[b] = num << 16 | den */
  OP_CPX,     /* pool[b] = re << 16 | im */
  OP_CPXI,    /* pool[b], pool[b+1] = IEEE bits */
  OP_BV,      /* pool[b] = body offset, pool[b+1] = length */
  OP_MBV,     /* pool[b] = body offset, pool[b+1] = length */
  OP_HALT,
  OP__COUNT
};

/* Function table entry. */
enum
{
  AN_FN_PROC = 0,
  AN_FN_CLOSURE = 1,
  AN_FN_MAIN = 2,
  AN_FN_GLOBAL_INIT = 3,
  AN_FN_FLAG_FREE = 0x80u /* set in kind if body accesses outer frame */
};

typedef struct an_fn
{
  uint32_t entry;     /* IR index */
  uint16_t max_stack; /* slots above base, frame headers included */
  uint8_t arity;      /* fixed parameters incl. continuation */
  uint8_t opt;        /* == arity: fixed; < arity: rest list after opt */
  uint8_t env;        /* closure environment size */
  uint8_t kind;
} an_fn;

/* ------------------------------------------------------------------ */
/* Loaded program                                                       */
/* ------------------------------------------------------------------ */

/* Declared learning-state object kinds (from lef metadata `(learn ...)'). */
enum
{
  AN_LK_EWMA = 1,
  AN_LK_CMS = 2,
  AN_LK_HIST = 3,
  AN_LK_LIN = 4
};

typedef struct an_learn_desc
{
  uint8_t kind;     /* AN_LK_EWMA .. AN_LK_LIN */
  uint32_t off;     /* byte offset in the learning region (8-byte aligned) */
  uint32_t size;    /* total bytes incl. 8-byte object header */
  uint32_t p0;      /* ewma: shift; cms: width_log2; hist: n_edges; lin: n */
  uint32_t p1;      /* cms: depth; hist: start index in learn_edges[] */
  int32_t lr_q16;   /* lin: learning rate (Q16) */
  int32_t max_step; /* lin: per-update weight step bound */
  int32_t w_min;    /* lin: minimum weight */
  int32_t w_max;    /* lin: maximum weight */
} an_learn_desc;

typedef struct an_prog
{
  uint8_t *body; /* copy of the lef body (owned) */
  uint32_t body_len;
  uint32_t mem_off, mem_len;   /* memory segment (symbol table) */
  uint32_t glob_off, glob_len; /* global init code */
  uint32_t prog_off, prog_len; /* program code */
  uint32_t entry;              /* main entry, program offset */
  uint32_t sym_off, sym_len;   /* symbol strings, body offsets */

  uint32_t *ir;
  uint32_t ir_len;
#if !defined(AN_KERNEL)
  uint16_t *ir_off; /* program-relative byte offset per IR insn (0xFFFF=init) */
#endif
  uint32_t *pool;
  uint32_t pool_len;
  an_fn *fns;
  uint16_t nfns;
  uint16_t fn_main;
  uint16_t fn_init;
  uint16_t nglobals;
  an_tier tier;
  uint32_t helpers;          /* enabled helper category bitmask at load */
  uint32_t learn_bytes;      /* exact region size from declarations, 0 = none */
  an_learn_desc *learn_objs; /* statically declared learning objects */
  uint16_t nlearn;
  int32_t *learn_edges; /* concatenated histogram edges */
  uint32_t nlearn_edges;
  /* closures with a rest parameter, from the metadata: program offset of
   * the entry << 8 | index of the rest argument */
  uint32_t *rest;
  uint16_t nrest;
  bool sig_verified; /* true if LEFS signature verified against a trusted key */
} an_prog;

/* sig.c: stateless hash-based signatures (SPHINCS+-BLAKE2s-128s) */
#define AN_SIG_ALG_SPX_B2S_128S 1u
#define AN_SIG_PK_BYTES 32u /* PK.seed (16) || PK.root (16) */
#define AN_SIG_KEYID_BYTES                                                 \
  8u                       /* BLAKE2s-256(key="an-lef-keyid-v1", PK)[0..7] \
                            */
#define AN_SIG_BYTES 7856u /* R(16) + FORS(2912) + HT(4928) */
#define AN_SIG_TRAILER_HDR \
  20u /* "LEFS"(4) slen(4) ver(1) alg(1) rsv(2) kid(8) */
#define AN_SIG_TRAILER_BYTES (AN_SIG_TRAILER_HDR + AN_SIG_BYTES)

typedef struct an_pubkey
{
  uint8_t key_id[AN_SIG_KEYID_BYTES];
  uint8_t pk[AN_SIG_PK_BYTES];
} an_pubkey;

typedef struct an_load_opts
{
  an_tier tier;
  uint32_t learn_max; /* max learning region bytes (capped at AN_MAX_LEARN) */
  uint32_t helpers;   /* bitmask of enabled helper categories (AN_HCAT_*) */
  const an_pubkey *pubkeys; /* trusted public keys (NULL if none) */
  uint32_t npubkeys;        /* number of trusted public keys */
  bool sig_enforce;         /* true: reject unsigned or untrusted lef */
} an_load_opts;

#define AN_MODEL_PK_BYTES 32u
#define AN_MODEL_HASH_BYTES 32u
#define AN_MODEL_MAX_OPTS 64u

/* Verified read-only model handle owned by the host/caller and shared across
 * VM instances.  Scratch memory (tensor_arena) lives per-VM. */
typedef struct an_model_info
{
  const void *model; /* opaque sbl_model * */
  uint8_t input_dtype;
  uint8_t input_rank;
  uint32_t input_shape[4];
  uint32_t input_bytes;
  uint32_t n_outputs;
  uint32_t scratch_bytes;
  uint64_t cost;
  uint8_t pkg_hash[AN_MODEL_HASH_BYTES];
} an_model_info;

/* ------------------------------------------------------------------ */
/* VM                                                                    */
/* ------------------------------------------------------------------ */

typedef struct an_config
{
  uint32_t stack_slots;   /* VM stack size in slots */
  uint32_t heap_bytes;    /* OBG long-lived GC heap size */
  uint32_t scratch_bytes; /* optional per-invocation scratch region (0 = off) */
  uint32_t depth_limit;   /* call depth */
  uint64_t budget;        /* instruction budget per run; 0 = unlimited */
  an_tier tier;
} an_config;

/* Error object kinds (AN_T_ERROR.f). */
enum
{
  AN_ERR_GENERIC = 0u,
  AN_ERR_READ = 1u,
  AN_ERR_FILE = 2u
};

/* Port flags (AN_T_PORT.f) and backing kinds (AN_T_PORT.x). */
enum
{
  AN_PORT_IN = 1u,
  AN_PORT_OUT = 2u,
  AN_PORT_OPEN = 4u,
  AN_PORT_BINARY = 8u
};

enum
{
  AN_PK_CONSOLE = 0u,
  AN_PK_STRING = 1u,
  AN_PK_BV = 2u,
  AN_PK_FILE = 3u
};

/* Frame kinds (AN_T_FRAME.f). */
enum
{
  AN_FK_NORMAL = 0,
  AN_FK_TOP, /* frame inserted for a tail call at top level */
  AN_FK_MAP,
  AN_FK_FOREACH,
  AN_FK_HANDLER,
  AN_FK_RAISED,
  AN_FK_CWV,          /* call-with-values: consumer waits for the values */
  AN_FK_GUARD,        /* %guard: thunk running, handler armed */
  AN_FK_GUARDED,      /* %guard: handler running; its value is the result */
  AN_FK_HANDLER_BUSY, /* handler frame currently running via raise-continuable
                       */
  AN_FK_CONT_RAISE,   /* return point of a continuable exception handler */
  AN_FK_DWIND_BEFORE, /* dynamic-wind: running before thunk */
  AN_FK_DWIND_THUNK,  /* dynamic-wind: running body thunk */
  AN_FK_DWIND_AFTER,  /* dynamic-wind: running after thunk (normal return) */
  AN_FK_DWIND_UNWIND  /* dynamic-wind: running after thunk (exception unwind) */
};

#define AN_NOFP 0xFFFFu
#define AN_PC_RESUME 0xFFFFFFF0u
#define AN_PC_HALT 0xFFFFFFF1u

#if !defined(AN_KERNEL)
#ifndef AN_MAX_ACTORS
#define AN_MAX_ACTORS 8u
#endif
#ifndef AN_ACTOR_STACK
#define AN_ACTOR_STACK 128u
#endif
#define AN_MAILBOX_CAP 8u
#define AN_ACTOR_QUANTUM 64u

enum an_actor_state
{
  AN_ACTOR_DEAD = 0,
  AN_ACTOR_READY = 1,
  AN_ACTOR_RUNNING = 2,
  AN_ACTOR_BLOCKED_RECV = 3,
  AN_ACTOR_BLOCKED_TIMER = 4
};

typedef struct an_actor
{
  uint8_t state;
  uint8_t mbox_head;
  uint8_t mbox_count;
  uint8_t pad;
  uint32_t irq_watch_mask;
  an_obj *stack;
  uint32_t stack_cap;
  uint32_t pc;
  uint32_t sp;
  uint32_t fp;
  uint32_t base;
  uint32_t clo;
  uint32_t depth;
  uint64_t wake_ns;
  an_obj mbox[AN_MAILBOX_CAP];
} an_actor;
#endif

typedef struct an_vm
{
  an_prog *prog;
  an_config cfg;

  an_obj *stack;
  uint32_t stack_cap;
  an_obj *globals;

  /* registers */
  uint32_t pc;
  uint32_t sp;
  uint32_t fp;   /* index of the current frame header, AN_NOFP at top */
  uint32_t base; /* index of argument 0 of the current activation */
  uint32_t clo;  /* heap ref of the current closure, 0 if none */
  uint32_t depth;
  uint64_t budget;
  bool unlimited;

  /* heap */
  uint32_t *heap;
  uint32_t heap_words;
#if defined(AN_GC_OBG)
  /* Experimental OBG-NG: [1 .. long_end) = OBG caches + bump reservoir;
   * [long_end .. heap_words) = optional per-invocation scratch region.
   * Hot allocation fields are packed together ahead of rem_set[] to stay
   * within 1-2 cache lines on the O(1) cache fast path. */
  uint32_t long_end;
  uint32_t bump_cur;
  uint32_t gc_trigger_live;
  uint32_t gc_urgent_live;
  uint32_t live_words;
  uint32_t live_objs;
  uint32_t gen1_min;
  uint32_t gen1_max;
  uint32_t cache_free[AN_OBG_CLASSES];
  uint8_t gc_phase; /* 0=IDLE, 1=MARK, 2=SWEEP */
  uint8_t root_phase;
  uint8_t root_actor;
  bool gc_major;
  bool gc_hard_rt;
  bool scratch_active;
  bool rem_overflow;
  uint32_t root_slot;
  uint32_t scratch_top;
  uint32_t alloc_cache_hits;
  uint32_t alloc_heap_carves;
  uint32_t alloc_scratch_hits;
  uint32_t sweep_cur;
  uint32_t sweep_end;
  uint32_t alloc_since_gc;
  uint32_t minor_since_major;
  uint32_t gc_minor_count;
  uint32_t gc_major_count;
  uint32_t gc_finish_count;
  uint32_t gc_rebalance_count;
  uint32_t gc_mark_ovf_count;
  uint32_t peak_live_words;
  uint16_t rt_mark_words;
  uint16_t rt_sweep_blocks;
  uint32_t scratch_peak_words;
  uint32_t scratch_oom_count;
  uint32_t promote_root;
  uint32_t rescan_cur;
  uint32_t perm_count;
  uint32_t rem_scan_cur;
  uint32_t rem_scan_end;
  uint32_t scan_obj;
  uint32_t scan_cur;
  bool scan_is_rem;
  uint32_t rem_count;
  uint32_t rem_set[AN_GC_REM_CAP];
#else
  uint32_t free_head;
#endif
  uint32_t mark_stack[AN_MARK_STACK];
  uint32_t mark_sp;
  bool mark_overflow;
  an_obj roots[AN_TMP_ROOTS];
  uint32_t nroots;
  /* learning-state region (helpers 128..): pointer-free, non-moving */
  uint8_t *learn;     /* live region, learn_bytes */
  uint8_t *learn_ref; /* reference snapshot, same size */
  uint32_t learn_bytes;

  /* read-only model slot + per-VM tensor scratch arena (outside GC heap) */
  const an_model_info *model;
  uint8_t *tensor_arena;
  uint32_t tensor_arena_bytes;

  /* host-supplied read-only event input for the current an_vm_event call */
  const uint8_t *event_in;
  uint32_t event_in_len;
  const void *event_sexp;
  bool booted;

  an_obj eq_a[AN_EQUAL_DEPTH]; /* equal? work stack */
  an_obj eq_b[AN_EQUAL_DEPTH];
  uint32_t gc_count;

  an_status status;
  an_obj result; /* top of stack when main halts */
  char errmsg[AN_ERRMSG];
#if !defined(AN_KERNEL)
  an_obj *main_stack;
  uint32_t main_stack_cap;
  an_obj *actor_stacks;
  an_actor actors[AN_MAX_ACTORS];
  uint8_t cur_actor;
  uint8_t actor_count;
  uint16_t actor_quantum;
  bool main_done;
  an_obj main_result;
#if AN_FEAT_PORTS
  an_obj cur_in;
  an_obj cur_out;
  an_obj cur_err;
#endif
#endif
  an_obj dyn_syms; /* interned AN_T_DSYM list for string->symbol */
} an_vm;

/* ------------------------------------------------------------------ */
/* API                                                                   */
/* ------------------------------------------------------------------ */

/* sig.c (compiled when AN_SIG is defined: always on boom, opt-in elsewhere) */
#if defined(AN_SIG)
void an_sig_key_id (const uint8_t pk[AN_SIG_PK_BYTES],
                    uint8_t out[AN_SIG_KEYID_BYTES]);
bool an_sig_verify (const uint8_t *msg, uint32_t msg_len,
                    const uint8_t sig[AN_SIG_BYTES],
                    const uint8_t pk[AN_SIG_PK_BYTES]);
#endif

/* lef.c + verify.c */
bool an_parse_helpers (const char *spec, uint32_t *out);
uint32_t an_helper_cat_count (void);
const char *an_helper_cat_name (uint32_t idx);
bool an_helper_cat_enabled (uint32_t mask, const char *name);
an_status an_load_with (const uint8_t *buf, uint32_t len,
                        const an_load_opts *opts, an_prog *out, char *err,
                        uint32_t errlen);
an_status an_load (const uint8_t *buf, uint32_t len, an_tier tier, an_prog *out,
                   char *err, uint32_t errlen);
void an_unload (an_prog *p);

/* model.c (compiled when AN_MODEL is defined) */
#if defined(AN_MODEL)
an_status an_model_query_mem (const uint8_t *pkg, size_t len, size_t *model_mem,
                              size_t *scratch_mem);
an_status an_model_load (const uint8_t *pkg, size_t len,
                         const uint8_t pubkey[AN_MODEL_PK_BYTES],
                         uint8_t *model_mem, size_t model_mem_bytes,
                         an_model_info *out);
an_status an_model_choose_raw (const an_model_info *mi,
                               const uint8_t *ctx_bytes, uint32_t ctx_len,
                               const uint32_t *option_ids, uint32_t n_opts,
                               uint8_t *arena, uint32_t arena_bytes,
                               uint32_t *out_choice, int32_t *out_scores);
#endif

/* vm */
an_status an_vm_init (an_vm *vm, an_prog *p, const an_config *cfg);
void an_vm_fini (an_vm *vm);
an_status an_vm_attach_model (an_vm *vm, const an_model_info *model,
                              uint8_t *arena, uint32_t arena_bytes);
an_status an_vm_boot (an_vm *vm); /* run global init once */
an_status an_vm_run (an_vm *vm);  /* global init, then main */
uint32_t an_vm_backtrace (const an_vm *vm, uint32_t *pcs_out, uint32_t cap);

/* disassembly / IR dump for tools (no allocation) */
const char *an_op_name (uint8_t op);
const char *an_status_name (an_status s);

/* csexp.c: canonical and readable s-expressions (flat, bounded, read-only) */
/* overridable so that bounded model checking can use smaller tables */
#ifndef AN_CSEXP_NODES
#define AN_CSEXP_NODES 512u
#endif
#ifndef AN_CSEXP_DEPTH
#define AN_CSEXP_DEPTH 8u
#endif
#define AN_CSEXP_MAX_ATOM 4096u
#define AN_CSEXP_MAX_LEN 65536u
#define AN_CSEXP_NONE 0xFFFFu

/* an_csnode.atom values */
#define AN_CS_LIST 0u
#define AN_CS_ATOM 1u   /* canonical atom, or readable symbol/number */
#define AN_CS_STRING 2u /* readable double-quoted string */

typedef struct an_csnode
{
  uint8_t atom;
  uint32_t off;   /* atom: offset of its bytes in the input */
  uint32_t len;   /* atom: length */
  uint16_t first; /* list: first child */
  uint16_t next;  /* next sibling */
  uint16_t count; /* list: number of children */
} an_csnode;

typedef struct an_csexp
{
  an_csnode node[AN_CSEXP_NODES];
  uint16_t n;      /* node 0 is the root */
  uint32_t buflen; /* input buffer length passed to the parser */
} an_csexp;

an_status an_csexp_parse (const uint8_t *buf, uint32_t len, an_csexp *out);
an_status an_csexp_parse_slice (const uint8_t *buf, uint32_t start,
                                uint32_t end, an_csexp *out);
an_status an_sexp_parse (const uint8_t *buf, uint32_t len, an_csexp *out);
bool an_csexp_atom_is (const an_csexp *s, const uint8_t *buf, uint16_t id,
                       const char *lit);
bool an_csexp_atom_u32 (const an_csexp *s, const uint8_t *buf, uint16_t id,
                        uint32_t max, uint32_t *out);
bool an_csexp_atom_i32 (const an_csexp *s, const uint8_t *buf, uint16_t id,
                        int32_t min, int32_t max, int32_t *out);

an_status an_vm_event (an_vm *vm, const uint8_t *in, uint32_t len,
                       const an_csexp *parsed);

/* event.c: bounded batch react ABI (no control flow) */
#define AN_REACT_ABI 1u
#define AN_REACT_MAX_ACTS 32u
#define AN_REACT_STR_CAP 256u

#define AN_REACT_ARG_NONE 0u
#define AN_REACT_ARG_INT 1u
#define AN_REACT_ARG_STR 2u

enum an_react_op
{
  AN_REACT_ALLOW = 1,
  AN_REACT_LOG,
  AN_REACT_ALERT,
  AN_REACT_RATE_LIMIT,
  AN_REACT_KILL,
  AN_REACT_BLOCK,
  AN_REACT_ISOLATE,
  AN_REACT_QUARANTINE
};

typedef struct an_react_act
{
  uint16_t op;
  uint16_t flags; /* bits 0..1: arg[0] kind, bits 2..3: arg[1] kind */
  uint32_t arg[2];
} an_react_act;

typedef struct an_react
{
  uint32_t version;
  uint16_t n_acts;
  uint16_t flags;
  uint16_t str_used;
  uint16_t pad;
  an_react_act act[AN_REACT_MAX_ACTS];
  char strbuf[AN_REACT_STR_CAP];
} an_react;

an_status an_react_from_obj (const an_vm *vm, an_obj obj, an_react *out);
uint32_t an_react_render (const an_react *r, char *buf, uint32_t cap);

/* ------------------------------------------------------------------ */
/* Internal helpers shared between core files                            */
/* ------------------------------------------------------------------ */

static inline an_obj an_mk (uint8_t t, uint16_t x, uint32_t v)
{
  an_obj o;
  o.t = t;
  o.f = 0;
  o.x = x;
  o.v = v;
  return o;
}

static inline an_obj an_false (void)
{
  return an_mk (AN_T_BOOL, 0, 0);
}
static inline an_obj an_true (void)
{
  return an_mk (AN_T_BOOL, 0, 1);
}
static inline an_obj an_bool (bool b)
{
  return an_mk (AN_T_BOOL, 0, b ? 1u : 0u);
}
static inline an_obj an_null (void)
{
  return an_mk (AN_T_NULL, 0, 0);
}
static inline an_obj an_eof (void)
{
  return an_mk (AN_T_EOF, 0, 0);
}
static inline an_obj an_unspec (void)
{
  return an_mk (AN_T_NONE, 0, 0);
}
static inline an_obj an_int (int32_t i)
{
  return an_mk (AN_T_INT, 0, (uint32_t)i);
}
static inline int32_t an_int_val (an_obj o)
{
  return (int32_t)o.v;
}

static inline bool an_is_false (an_obj o)
{
  return o.t == AN_T_BOOL && o.v == 0u;
}

/* Byte helpers (big-endian, as written by laco). */
static inline uint16_t an_be16 (const uint8_t *p)
{
  return (uint16_t)(((uint32_t)p[0] << 8) | (uint32_t)p[1]);
}

static inline uint32_t an_be32 (const uint8_t *p)
{
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8)
         | (uint32_t)p[3];
}

/*@ requires n == 0 || \valid((uint8_t *)dst + (0 .. n - 1));
    requires n == 0 || \valid_read((const uint8_t *)src + (0 .. n - 1));
    assigns ((uint8_t *)dst)[0 .. n - 1] \from ((const uint8_t *)src)[0 .. n -
   1]; */
void an_memcpy (void *dst, const void *src, size_t n);
/*@ requires n == 0 || \valid((uint8_t *)dst + (0 .. n - 1));
    assigns ((uint8_t *)dst)[0 .. n - 1] \from c; */
void an_memset (void *dst, uint8_t c, size_t n);
void an_strlcpy (char *dst, const char *src, uint32_t cap);
void an_set_err (char *err, uint32_t errlen, const char *msg, uint32_t num);

/* heap.c */
#define AN_HK_FREE 0u
#define AN_HK_PAIR 1u
#define AN_HK_VECTOR 2u
#define AN_HK_CLOSURE 3u
#define AN_HK_BYTES 4u  /* mut string, mut bytevector */
#define AN_HK_FLOAT2 5u /* inexact complex */

an_status an_heap_init (an_vm *vm, uint32_t bytes);
an_status an_heap_init_ex (an_vm *vm, uint32_t long_bytes,
                           uint32_t scratch_bytes);
uint32_t an_alloc (an_vm *vm, uint32_t kind, uint32_t payload_words);
void an_gc (an_vm *vm);
#if defined(AN_GC_OBG)
void an_gc_minor (an_vm *vm);
void an_gc_major (an_vm *vm);
void an_gc_step (an_vm *vm, uint32_t work_budget);
void an_gc_set_hard_rt (an_vm *vm, bool enable, uint32_t trigger_pct);
uint32_t an_gc_fallback_finish_count (const an_vm *vm);
uint32_t an_gc_fallback_rebalance_count (const an_vm *vm);
void an_heap_mark_perm (an_vm *vm, uint32_t ref);
uint32_t an_heap_live_objs (const an_vm *vm);
void an_scratch_begin (an_vm *vm);
an_status an_scratch_end (an_vm *vm, an_obj *ret);
#endif
uint32_t an_heap_size (const an_vm *vm, uint32_t ref);
an_obj an_heap_get (const an_vm *vm, uint32_t ref, uint32_t slot);
void an_heap_set (an_vm *vm, uint32_t ref, uint32_t slot, an_obj o);
uint32_t an_heap_word (const an_vm *vm, uint32_t ref, uint32_t w);
void an_heap_set_word (an_vm *vm, uint32_t ref, uint32_t w, uint32_t val);
uint8_t an_heap_byte (const an_vm *vm, uint32_t ref, uint32_t byte_index);
void an_heap_set_byte (an_vm *vm, uint32_t ref, uint32_t byte_index, uint8_t b);
bool an_push_root (an_vm *vm, an_obj o);
void an_pop_roots (an_vm *vm, uint32_t n);
bool an_is_heap_type (uint8_t t);

/* closure layout in the heap (payload words) */
#define AN_CLO_W_INFO 0u  /* fn index (16) | arity (8) | env (8) */
#define AN_CLO_W_SBASE 1u /* static link: definer's base, or AN_NOFP */
#define AN_CLO_W_SCLO 2u  /* static link: definer's closure ref */
#define AN_CLO_W_ENV 3u   /* env objects start here, 2 words each */

/* bytes objects: word 0 = length, bytes from word 1 */
#define AN_BYTES_W_LEN 0u

/* bignum objects: AN_HK_BYTES block, word 0 = nlimbs, words 1..n = LE limbs.
 * 64 limbs = 2048 bits (fits inside OBG fixed class 6, zero large overflow). */
#define AN_BIGNUM_MAX_LIMBS 64u

#endif /* ANIMULA_AN_H */
