;; SPDX-License-Identifier: GPL-2.0-or-later
;; Copyright (C) 2026-2027
;;     "Mu Lei" known as "NalaGinrut" <roy@hardenedlinux.org>
;;
;; Animula-NG is free software: you can redistribute it and/or modify
;; it under the terms of the GNU General Public License as published
;; by the Free Software Foundation, either version 2 of the License,
;; or (at your option) any later version.
;;
;; Animula-NG is distributed in the hope that it will be useful,
;; but WITHOUT ANY WARRANTY; without even the implied warranty of
;; MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
;; GNU General Public License for more details.
;;
;; You should have received a copy of the GNU General Public License
;; along with this program.  If not, see <http://www.gnu.org/licenses/>.
;;; animula-ng ISA spec -- single source of truth
;;; Consumers: animula-ng verifier (C, generated tables), laco kernel-tier
;;; backend checks, Lean model.  Version 0.0.1 (draft).
;;;
;;; Status of this draft: derived from reading animula vm.c / vm.h /
;;; primitives.[ch] / lef.c and laco assembler/sasm.scm, lir.scm,
;;; primitives.scm at their current HEAD.  Items marked (confirm) still
;;; need checking against real laco output.

(animula-isa-spec
 (version "0.0.1")
 (status "implemented by animula-ng 0.0.1; see doc/design.md")

 ;; ------------------------------------------------------------------
 ;; Vocabulary
 ;; ------------------------------------------------------------------
 (units
  (slot   "one Object on the VM stack")
  (fh     "frame header pushed by a normal PRELUDE: 2 slots
           [FRAME kind, saved fp, return pc] [FRAME2 saved base, saved closure]"))

 (treatments
  (allow  "the verifier proves everything statically; no runtime check")
  (check  "allowed; the VM performs the listed runtime check, the verifier
           proves no path bypasses it")
  (reject "the verifier rejects the lef"))

 (tiers full kernel)

 (budget-forms
  ((const n)               "deduct n per execution")
  ((per-elem arg k)        "deduct k per element of the list/vector in argument arg (0-based, TOS last)")
  ((per-byte arg k)        "deduct k per byte/char of argument arg")
  ((per-node arg k)        "deduct k per visited node of a structure (equal?)")
  ((per-byte-count arg k)  "deduct k per byte requested by the integer size in argument arg")
  ((log2-of arg k)         "deduct k per bit of the integer in argument arg")
  ((alloc n)               "deduct n per object allocated, in addition to the rest"))

 ;; ------------------------------------------------------------------
 ;; Calling convention (ng semantics; replaces the old mode bits)
 ;; ------------------------------------------------------------------
 (calling-convention
  (call-sequence
   "PRELUDE(mode, argc)  arg_0 ... arg_{argc-1}  CALL-x
    arg_0 is the continuation slot k.  Calls are well nested: the verifier
    keeps a chain of pending preludes in its abstract state, and each CALL-x
    consumes the innermost one.  The PRELUDE mode is a static annotation:
    the verifier pairs it with its call and the IR encodes the result as
    CALL-* or TCALL-*.  No VM state depends on it at run time.")
  (modes
   (2 normal "pushes the frame header; the call leaves exactly 1 slot")
   (0 tail-call "no header; the call is a terminator")
   (1 tail-rec "same as tail-call (self tail recursion is just a tail call)")
   (3 reserved reject))
  (call-effect
   "Uniform for every callee type: procedure / closure: enter it;
    primitive 0 or 14 (a continuation): deliver arg_0, argc must be 1;
    other primitive: arg_0 is the continuation, args 1.. are its inputs.")
  (arity-check
   "argc comes from the PRELUDE operand (static), never from sp - fp.
    Fixed arity => equal; rest args (opt < arity) => argc >= opt.
    Mismatch => abort (fail closed).")
  (rest-args "argc - opt trailing args are packed into a list; argc <= 63.")
  (return "PRIMITIVE 14 (restore) pops the frame at fp and delivers TOS.")
  (tail-call
   "Reuses the current activation: args move down to the activation base.
    Exception: a closure whose static link points into the current
    activation keeps that region (laco lets non-escaping closures read
    parent locals through the static link); it then runs on top of it and
    returns straight to the caller.  At top level a header is inserted so
    the callee has a frame; returning there halts.")
  (free-variables
   "FREE(up, off), up > 0: inside a closure follow the static link captured
    at closure creation (definer base + definer closure); otherwise follow
    the frame chain (the caller is the lexical parent of procedures laco
    lifts).  Runtime-checked against the live stack.")
  (call-depth
   "Runtime limit; tail calls do not count.  Stack capacity is checked at
    every function entry against the callee's verified max_stack."))

 (numbers
  (int "32-bit exact")
  (rational "16-bit numerator and denominator, sign in the tag")
  (rule "integral results stay exact while they fit 32 bits; non-integral
         results stay exact while they fit 16/16; otherwise inexact (full
         tier) or AN_E_OVERFLOW (kernel tier, and every no-float build).
         No bignum yet."))

 ;; ------------------------------------------------------------------
 ;; Instructions
 ;; stack = (pop n push m) in slots, unless stated otherwise
 ;; ------------------------------------------------------------------
 (instructions

  ;; ---- single encoding ----
  (instr LOCAL_REF (bits "0000 xxxx") (len 1) (operand (offset x))
         (stack (pop 0 push 1)) (budget (const 1))
         (verify "offset < env_size(fn) + depth_above_local_base")
         (full allow) (kernel allow))
  (instr LOCAL_REF_EXTEND (bits "0001 xxxx") (len 1) (operand (offset (+ x 16)))
         (same-as LOCAL_REF))
  (instr FREE_REF (bits "0010 xxxx  xxaaaaaa") (len 2)
         (operand (offset "xxxx xx (6 bits)") (up "aaaaaa"))
         (stack (pop 0 push 1)) (budget (const 1))
         (verify "up <= nesting_depth(closure) from metadata")
         (runtime "frame-chain length >= up, else abort (second line of defence)")
         (full check) (kernel check))
  (instr CALL_FREE (bits "0011 xxxx  xxaaaaaa") (len 2)
         (operand (offset "6 bits") (up "6 bits"))
         (stack call-x) (budget (const 1))
         (verify "as FREE_REF; a pending prelude exists")
         (runtime "callee is callable; arity check; call depth")
         (full check) (kernel check))
  (instr CALL_LOCAL (bits "0100 xxxx") (len 1) (operand (offset x))
         (stack call-x) (budget (const 1))
         (verify "as LOCAL_REF; a pending prelude exists")
         (runtime "callee is callable; arity check; call depth")
         (full check) (kernel check))
  (instr CALL_LOCAL_EXTEND (bits "0101 xxxx") (len 1) (operand (offset (+ x 16)))
         (same-as CALL_LOCAL))
  (instr FREE_ASSIGN (bits "0110 xxxx  xxaaaaaa") (len 2)
         (stack (pop 1 push 0)) (budget (const 1))
         (verify "as FREE_REF") (runtime "as FREE_REF; region-pointer write barrier (boom)")
         (full check) (kernel check))
  (instr LOCAL_ASSIGN (bits "0111 xxxx  xxxxxxxx") (len 2) (operand (offset "12 bits"))
         (stack (pop 1 push 0)) (budget (const 1))
         (verify "as LOCAL_REF")
         (full allow) (kernel allow))

  ;; ---- double encoding (1010) ----
  (instr PRELUDE (bits "1010 0000  aaaaaamm") (len 2)
         (operand (argc "aaaaaa, 0..63") (mode "mm"))
         (stack (push-fh 1)) (budget (const 1))
         (verify "mode 3 reject; 1 <= argc <= 63; a tail prelude may not be
                  nested inside a pending normal prelude; push a pending prelude")
         (full allow) (kernel allow))
  (instr LOCAL_REF_HIGH (bits "1010 0001  xxxxxxxx") (len 2) (operand (offset (+ x 32)))
         (same-as LOCAL_REF))
  (instr CALL_LOCAL_HIGH (bits "1010 0010  xxxxxxxx") (len 2) (operand (offset (+ x 32)))
         (same-as CALL_LOCAL))
  (instr GLOBAL_VAR_ASSIGN (bits "1010 0011  xxxxxxxx") (len 2) (operand (index x))
         (stack (pop 1 push 1)) (note "pushes NONE; laco must POP it when unused")
         (budget (const 1))
         (verify "index < global_count")
         (runtime "region-pointer write barrier (boom)")
         (full check) (kernel check))
  (instr GLOBAL_VAR_REF (bits "1010 0100  xxxxxxxx") (len 2) (operand (index x))
         (stack (pop 0 push 1)) (budget (const 1))
         (verify "index < global_count")
         (full allow) (kernel allow))
  (instr CALL_GLOBAL_VAR (bits "1010 0101  xxxxxxxx") (len 2) (operand (index x))
         (stack call-x) (budget (const 1))
         (verify "index < global_count; a pending prelude exists")
         (runtime "callee is callable; arity check; call depth")
         (full check) (kernel check))
  (reserved (bits "1010 0110..1010 1111") (full reject) (kernel reject))

  ;; ---- triple encoding (1011) ----
  (instr CALL_PROC (bits "1011 0000  hhhhhhhh llllllll") (len 3) (operand (entry "u16"))
         (stack call-x) (budget (const 1))
         (verify "entry is a function start in the metadata function table; pending prelude; argc = arity(entry) or rest rule")
         (runtime "call depth")
         (full check) (kernel check))
  (instr F_JMP (bits "1011 0001  hhhhhhhh llllllll") (len 3) (operand (target "u16"))
         (stack (pop 1 push 0)) (budget (const 1))
         (verify "target is an instruction boundary inside the same function;
                  depth and pending-prelude stack equal at every join point")
         (full allow) (kernel allow))
  (instr JMP (bits "1011 0010  hhhhhhhh llllllll") (len 3) (operand (target "u16"))
         (stack (pop 0 push 0)) (budget (const 1))
         (verify "as F_JMP")
         (full allow) (kernel allow))
  (instr VEC_REF (bits "1011 0011 ...") (len 3)
         (note "never implemented in VM or laco")
         (full reject) (kernel reject))
  (instr GLOBAL_VAR_ASSIGN_EXTEND (bits "1011 0100  hhhhhhhh llllllll") (len 3)
         (operand (index "u16 + 256"))
         (note "laco emits 3 bytes; old VM reads a 4th byte (old-VM bug). Spec follows laco.")
         (same-as GLOBAL_VAR_ASSIGN))
  (instr GLOBAL_VAR_REF_EXTEND (bits "1011 0101  hhhhhhhh llllllll") (len 3)
         (operand (index "u16 + 256")) (same-as GLOBAL_VAR_REF))
  (instr CALL_GLOBAL_VAR_EXTEND (bits "1011 0110  hhhhhhhh llllllll") (len 3)
         (operand (index "u16 + 256")) (same-as CALL_GLOBAL_VAR))
  (reserved (bits "1011 0111..1011 1111") (full reject) (kernel reject))

  ;; ---- quadruple encoding (1000) ----
  (instr VEC_SET (bits "1000 0000 ...") (len 4)
         (note "never implemented") (full reject) (kernel reject))
  (instr CLOSURE_ON_HEAP (bits "1000 0001  aaaaffff hhhhhhhh llllllll") (len 4)
         (operand (arity "4 bits, 0..15") (frame-size "4 bits, 0..15") (entry "u16"))
         (stack (pop frame-size push 1)) (budget (alloc 1))
         (verify "entry is a function start; metadata env_size(entry) = frame-size")
         (runtime "allocation may fail => abort (fail closed)")
         (full check) (kernel check))
  (instr CLOSURE_ON_STACK (bits "1000 0010 ...") (len 4)
         (note "PANIC stub in old VM; laco never emits it") (full reject) (kernel reject))

  (reserved (bits "1001 xxxx") (full reject) (kernel reject))

  ;; ---- special ----
  (instr PRIMITIVE (bits "1100 nnnn") (len 1) (operand (pn n))
         (stack (primitive pn)) (budget (primitive pn))
         (verify "pn in the tier whitelist; stack effect per primitive table")
         (full (primitive pn)) (kernel (primitive pn)))
  (instr PRIMITIVE_EXT (bits "1101 hhhh  llllllll") (len 2) (operand (pn "(h<<8 | l) + 16"))
         (same-as PRIMITIVE))

  (instr OBJ_FALSE  (bits "1110 0000") (len 1) (stack (pop 0 push 1)) (budget (const 1)) (full allow) (kernel allow))
  (instr OBJ_TRUE   (bits "1110 0001") (len 1) (stack (pop 0 push 1)) (budget (const 1)) (full allow) (kernel allow))
  (instr OBJ_CHAR   (bits "1110 0011  cccccccc") (len 2) (stack (pop 0 push 1)) (budget (const 1)) (full allow) (kernel allow))
  (instr OBJ_NULL   (bits "1110 0100") (len 1) (stack (pop 0 push 1)) (budget (const 1))
         (note "old VM: no-op (pushes nothing) -- old-VM bug; laco does not emit it")
         (full allow) (kernel allow))
  (instr OBJ_NONE   (bits "1110 0101") (len 1) (stack (pop 0 push 1)) (budget (const 1))
         (note "same as OBJ_NULL") (full allow) (kernel allow))
  (instr OBJ_SYMBOL (bits "1110 0110  hhhhhhhh llllllll") (len 3) (stack (pop 0 push 1)) (budget (const 1))
         (verify "offset points at a symbol table entry")
         (full allow) (kernel allow))
  (instr OBJ_GENERAL (bits "1110 0010  tttttttt payload...") (len variable)
         (stack (general-object t)) (budget (general-object t))
         (full (general-object t)) (kernel (general-object t)))

  (instr HALT (bits "1111 1111") (len 1) (stack (terminator)) (budget (const 1))
         (full allow) (kernel allow))
  (reserved (bits "1111 0000..1111 1110, 1111xxxx xxxxxxxx") (full reject) (kernel reject)))

 ;; ------------------------------------------------------------------
 ;; General object literals (OBJ_GENERAL type byte t)
 ;; ------------------------------------------------------------------
 (general-objects
  (obj imm_int   (payload "4 bytes, big-endian") (stack (pop 0 push 1)) (full allow) (kernel allow))
  (obj string    (payload "NUL-terminated") (stack (pop 0 push 1))
       (verify "terminator inside the code segment, length <= MAX_STR_LEN") (full allow) (kernel allow))
  (obj keyword   (payload "NUL-terminated") (same-as string))
  (obj procedure (payload "u16 entry, u8 arity, u8 opt") (stack (pop 0 push 1))
       (verify "entry is a function start; arity/opt match metadata") (full allow) (kernel allow))
  (obj primitive (payload "4 bytes pn") (stack (pop 0 push 1))
       (verify "pn < PRIM_MAX and pn in the tier whitelist -- a primitive
                object is callable later, so it is checked like PRIMITIVE")
       (full allow) (kernel allow))
  (obj pair      (payload none) (stack (pop 2 push 1)) (budget (alloc 1)) (full check) (kernel check))
  (obj list      (payload "u16 size") (stack (pop size push 1)) (budget (alloc size)) (full check) (kernel check))
  ;; element 0 is TOS (the elements are pushed last to first)
  (obj vector    (payload "u16 size") (stack (pop size push 1)) (budget (alloc size)) (full check) (kernel check))
  (obj real      (payload "4 bytes IEEE float") (stack (pop 0 push 1))
       (full allow) (kernel reject) (note "no FPU use inside the kernel VM"))
  (obj rational_pos (payload "u16 num, u16 den") (stack (pop 0 push 1))
       (verify "den != 0") (full allow) (kernel allow))
  (obj rational_neg (same-as rational_pos))
  (obj complex_exact (payload "u16 re, u16 im") (stack (pop 0 push 1)) (full allow) (kernel allow))
  (obj complex_inexact (payload "8 bytes") (stack (pop 0 push 1)) (full allow) (kernel reject))
  (obj mut_bytevector (payload "u16 size, size bytes") (stack (pop 0 push 1)) (budget (alloc 1))
       (note "old VM allocates but never copies the bytes -- old-VM bug")
       (verify "payload inside code segment") (full check) (kernel check))
  (obj bytevector (payload "u16 size, size bytes") (stack (pop 0 push 1))
       (verify "payload inside code segment") (full allow) (kernel allow))
  (obj other (full reject) (kernel reject)))

 ;; ------------------------------------------------------------------
 ;; Primitives
 ;; stack default: (pop arity push 1); budget default: (const 1)
 ;; arity = what the VM actually pops (old call_prim), not old ptab field
 ;; ------------------------------------------------------------------
 (primitives
  (prim 0   return      (arity 0) (stack (pop 0 push 0))
        (note "no-op; laco uses it as a tail marker / k value") (full allow) (kernel allow))
  (prim 1   pop         (arity 1) (stack (pop 1 push 0))
        (note "old VM pops only if sp != 0; ng: verifier requires depth >= 1")
        (full allow) (kernel allow))
  (prim 2   +           (arity 2) (full check) (kernel check) (runtime "type check; overflow => promote or abort per numeric spec"))
  (prim 3   -           (arity 2) (full check) (kernel check))
  (prim 4   *           (arity 2) (full check) (kernel check))
  (prim 5   /           (arity 2) (full check) (kernel check) (runtime "division by zero => abort"))
  (prim 6   display     (arity 1) (full check) (kernel reject)
        (note "ng must not free the argument (old VM frees mut_string: use-after-free)"))
  (prim 7   apply       (arity 2) (budget (per-elem 1 1)) (full check) (kernel reject)
        (runtime "list length <= 63; enters callee without C re-entry"))
  (prim 8   not         (arity 1) (full allow) (kernel allow))
  (prim 9   =           (arity 2) (full check) (kernel check))
  (prim 10  <           (arity 2) (full check) (kernel check))
  (prim 11  >           (arity 2) (full check) (kernel check))
  (prim 12  <=          (arity 2) (full check) (kernel check))
  (prim 13  >=          (arity 2) (full check) (kernel check))
  (prim 14  restore     (arity 0) (stack (return)) (full allow) (kernel allow))
  (prim 15  reserved-1  (full reject) (kernel reject))
  (prim 16  modulo      (arity 2) (full check) (kernel check) (runtime "type; divisor != 0"))
  (prim 17  remainder   (arity 2) (full check) (kernel check) (runtime "type; divisor != 0"))
  (prim 18  for-each    (arity 2) (full check) (kernel reject)
        (note "ng: bytecode library, not a C primitive (no C re-entry)"))
  (prim 19  map         (arity 2) (full check) (kernel reject) (note "as for-each"))
  (prim 20  list-ref    (arity 2) (budget (per-elem 0 1)) (full check) (kernel check) (runtime "index in range"))
  (prim 21  list-set!   (arity 3) (budget (per-elem 0 1)) (full check) (kernel check)
        (note "old VM: unhandled => panic") (runtime "index in range; write barrier"))
  (prim 22  append      (arity 2) (budget (per-elem 0 1)) (budget-also (alloc per-elem 0)) (full check) (kernel check))
  (prim 23  eqv?        (arity 2) (full allow) (kernel allow) (note "old VM: called through mismatched fn type"))
  (prim 24  eq?         (arity 2) (full allow) (kernel allow))
  (prim 25  equal?      (arity 2) (budget (per-node 0 1)) (full check) (kernel check)
        (note "ng: iterative with an explicit bounded work stack, no C recursion"))
  (prim 26  usleep      (arity 1) (full check) (kernel reject))
  (prim 27  device-configure! (arity 1) (full check) (kernel reject)
        (note "old ptab says 2, call_prim pops 1 -- spec follows laco's call sites (confirm)"))
  (prim 28  gpio-set!   (arity 2) (full check) (kernel reject))
  (prim 29  gpio-toggle! (arity 1) (full check) (kernel reject))
  (prim 30  get-board-id (arity 0) (full allow) (kernel reject) (note "old ptab says 2"))
  (prim 31  cons        (arity 2) (budget (alloc 1)) (full check) (kernel check))
  (prim 32  car         (arity 1) (full check) (kernel check) (runtime "pair"))
  (prim 33  cdr         (arity 1) (full check) (kernel check) (runtime "pair"))
  (prim 34  read-char   (arity 0) (full check) (kernel reject))
  (prim 35  read-string (arity 1) (full check) (kernel reject) (note "old VM: unhandled => panic"))
  (prim 36  read-line   (arity 0) (full check) (kernel reject))
  (prim 37  list->string (arity 1) (budget (per-elem 0 1)) (full check) (kernel check))
  (prim 38  i2c-read-byte!  (arity 3) (full check) (kernel reject))
  (prim 39  i2c-write-byte! (arity 4) (full check) (kernel reject))
  (prim 40  null?       (arity 1) (full allow) (kernel allow))
  (prim 41  pair?       (arity 1) (full allow) (kernel allow))
  (prim 42  spi-transceive! (arity 4) (full check) (kernel reject))
  (prim 43  i2c-read-list!  (arity 3) (full check) (kernel reject))
  (prim 44  i2c-write-list! (arity 3) (full check) (kernel reject))
  (prim 45  with-exception-handler (arity 2) (full check) (kernel reject)
        (note "ng: handler marker frame on the VM stack; raise unwinds to it; no C re-entry"))
  (prim 46  raise       (arity 1) (stack (pop 1 push 1)) (full check) (kernel check)
        (note "kernel: aborts the invocation, verdict per fail-closed policy"))
  (prim 47  raise-continuable (arity 1) (stack (pop 1 push 1)) (full check) (kernel reject)
        (note "full: invokes nearest active with-exception-handler handler and resumes on return"))
  (prim 48  %error      (arity 2) (stack (pop 2 push 1)) (budget (alloc 1)) (full check) (kernel check)
        (note "(%error message irritants): raises a new error object; message is a string or symbol.
               (scheme base) defines the variadic `error' over it.  kernel: aborts like raise"))
  (prim 49  error-object? (arity 1) (full allow) (kernel allow))
  (prim 50  error-object-message (arity 1) (full check) (kernel check) (runtime "error object"))
  (prim 51  error-object-irritants (arity 1) (full check) (kernel check) (runtime "error object"))
  (prim 52  read-error? (arity 1) (full allow) (kernel allow))
  (prim 53  file-error? (arity 1) (full allow) (kernel allow))
  (prim 54  dynamic-wind (arity 3) (full check) (kernel reject)
        (note "escape-safe dynamic-wind without first-class call/cc"))
  (prim 55  list?       (arity 1) (budget (per-elem 0 1)) (full allow) (kernel allow))
  (prim 56  string?     (arity 1) (full allow) (kernel allow))
  (prim 57  char?       (arity 1) (full allow) (kernel allow))
  (prim 58  keyword?    (arity 1) (full allow) (kernel allow))
  (prim 59  symbol?     (arity 1) (full allow) (kernel allow))
  (prim 60  procedure?  (arity 1) (full allow) (kernel allow))
  (prim 61  primitive?  (arity 1) (full allow) (kernel allow))
  (prim 62  boolean?    (arity 1) (full allow) (kernel allow))
  (prim 63  number?     (arity 1) (full allow) (kernel allow))
  (prim 64  integer?    (arity 1) (full allow) (kernel allow))
  (prim 65  real?       (arity 1) (full allow) (kernel allow))
  (prim 66  rational?   (arity 1) (full allow) (kernel allow))
  (prim 67  complex?    (arity 1) (full allow) (kernel allow))
  (prim 68  exact?      (arity 1) (full allow) (kernel allow) (note "old VM: unhandled => panic"))
  (prim 69  inexact?    (arity 1) (full allow) (kernel allow) (note "old VM: unhandled => panic"))
  (prim 70  i2c-read-bytevector!  (arity 3) (full check) (kernel reject))
  (prim 71  bytevector? (arity 1) (full allow) (kernel allow))
  (prim 72  %make-bytevector (arity 2) (budget (per-byte-count 0 1)) (full check) (kernel check)
        (runtime "size <= tier limit; allocation"))
  (prim 73  bytevector-length (arity 1) (full check) (kernel check))
  (prim 74  bytevector-u8-ref (arity 2) (full check) (kernel check) (runtime "index in range"))
  (prim 75  bytevector-u8-set! (arity 3) (full check) (kernel check) (runtime "index in range; mutable; byte value"))
  (prim 76  %bytevector-copy  (arity 3) (budget (per-byte 0 1)) (full check) (kernel check) (runtime "ranges"))
  (prim 77  %bytevector-copy! (arity 5) (budget (per-byte 2 1)) (full check) (kernel check) (runtime "ranges"))
  (prim 78  bytevector-append (arity 2) (budget (per-byte 0 1)) (full check) (kernel check))
  (prim 79  i2c-write-bytevector! (arity 3) (full check) (kernel reject))
  (prim 80  floor       (arity 1) (full check) (kernel check) (runtime "kernel: exact argument only"))
  (prim 81  floor/      (arity 2) (full check) (kernel check) (note "returns 2 values in Scheme; old VM pushes 1 object (confirm representation)"))
  (prim 82  ceiling     (arity 1) (full check) (kernel check) (runtime "kernel: exact only"))
  (prim 83  truncate    (arity 1) (full check) (kernel check) (runtime "kernel: exact only"))
  (prim 84  round       (arity 1) (full check) (kernel check) (runtime "kernel: exact only"))
  (prim 85  rationalize (arity 2) (full check) (kernel reject))
  (prim 86  floor-quotient    (arity 2) (full check) (kernel check) (runtime "divisor != 0"))
  (prim 87  floor-remainder   (arity 2) (full check) (kernel check) (runtime "divisor != 0"))
  (prim 88  truncate/         (arity 2) (full check) (kernel check) (note "as floor/"))
  (prim 89  truncate-quotient (arity 2) (full check) (kernel check) (runtime "divisor != 0"))
  (prim 90  truncate-remainder (arity 2) (full check) (kernel check) (runtime "divisor != 0"))
  (prim 91  numerator   (arity 1) (full check) (kernel check))
  (prim 92  denominator (arity 1) (full check) (kernel check))
  (prim 93  exact-integer? (arity 1) (full allow) (kernel allow))
  (prim 94  finite?     (arity 1) (full allow) (kernel allow))
  (prim 95  infinite?   (arity 1) (full allow) (kernel allow))
  (prim 96  nan?        (arity 1) (full allow) (kernel allow))
  (prim 97  zero?       (arity 1) (full check) (kernel check))
  (prim 98  positive?   (arity 1) (full check) (kernel check))
  (prim 99  negative?   (arity 1) (full check) (kernel check))
  (prim 100 odd?        (arity 1) (full check) (kernel check))
  (prim 101 even?       (arity 1) (full check) (kernel check))
  (prim 102 square      (arity 1) (full check) (kernel check))
  (prim 103 sqrt        (arity 1) (full check) (kernel reject) (note "may produce an inexact result"))
  (prim 104 exact-integer-sqrt (arity 1) (full check) (kernel check))
  (prim 105 expt        (arity 2) (budget (log2-of 1 1)) (full check) (kernel check)
        (runtime "kernel: exact non-negative integer exponent only, result size bound"))
  (prim 106 gpio-get    (arity 1) (full check) (kernel reject))
  (prim 107 vm-reset!   (arity 0) (full check) (kernel reject))
  (prim 108 %make-string (arity 2) (budget (per-byte-count 0 1)) (full check) (kernel check) (runtime "size <= tier limit"))
  (prim 109 string      (arity 1) (full check) (kernel check) (note "old VM: unhandled => panic; arity (confirm)"))
  (prim 110 string-length (arity 1) (full check) (kernel check))
  (prim 111 string-ref  (arity 2) (full check) (kernel check) (runtime "index in range"))
  (prim 112 string-set! (arity 3) (full check) (kernel check) (runtime "index; mutable"))
  (prim 113 string=?    (arity 2) (budget (per-byte 0 1)) (full check) (kernel check))
  (prim 114 substring   (arity 3) (budget (per-byte 0 1)) (full check) (kernel check) (runtime "ranges"))
  (prim 115 %string-append (arity 2) (budget (per-byte 0 1)) (full check) (kernel check)
        (note "old ptab names it \"substring\" (typo)"))
  (prim 116 %string-copy  (arity 3) (budget (per-byte 0 1)) (full check) (kernel check) (runtime "ranges"))
  (prim 117 %string-copy! (arity 5) (budget (per-byte 2 1)) (full check) (kernel check) (runtime "ranges"))
  (prim 118 %string-fill! (arity 4) (budget (per-byte 0 1)) (full check) (kernel check) (runtime "ranges"))
  (prim 119 fill-rect!  (target x86-baremetal) (full reject) (kernel reject) (note "laco-only, aniu target"))
  (prim 120 wait-frame  (target x86-baremetal) (full reject) (kernel reject))
  (prim 121 key-down?   (target x86-baremetal) (full reject) (kernel reject))
  ;; R7RS-small support (laco's (scheme base) builds the rest in Scheme)
  (prim 192 set-car!    (arity 2) (full check) (kernel check) (runtime "pair"))
  (prim 193 set-cdr!    (arity 2) (full check) (kernel check) (runtime "pair"))
  (prim 194 make-vector (arity 2) (budget (per-byte-count 0 1)) (full check) (kernel check)
        (runtime "length <= 65535"))
  (prim 195 vector-ref  (arity 2) (full check) (kernel check) (runtime "index in range"))
  (prim 196 vector-set! (arity 3) (full check) (kernel check) (runtime "index in range"))
  (prim 197 vector-length (arity 1) (full check) (kernel check))
  (prim 198 vector?     (arity 1) (full allow) (kernel allow))
  (prim 199 %values     (arity 1) (full check) (kernel check)
        (note "(%values list): one element is returned as itself; zero or
               several are returned as one tagged reference to the list (no
               copy; the rest-argument fold already made it), which passes
               through ordinary returns.  call-with-values spreads it onto the
               stack as the consumer's arguments.  Anywhere else it is a value
               of its own type (primitives reject it), as R7RS leaves that
               unspecified"))
  (prim 200 call-with-values (arity 2) (full check) (kernel reject)
        (note "builtin frame (kind cwv) holding the consumer; the producer is
               called with no arguments; the frame then becomes an ordinary call
               of the consumer that returns to the caller"))
  (prim 201 %guard      (arity 2) (full check) (kernel reject)
        (note "(%guard thunk handler): escape-only catch.  Calls thunk under a
               guard frame; raise (or a run-time error of type/range/arity/
               division/overflow) unwinds to the frame and the handler's value
               is the result.  The base for R7RS guard; no continuations"))
  (prim 202 exact       (arity 1) (full check) (kernel check) (runtime "integral when inexact"))
  (prim 203 inexact     (arity 1) (full check) (kernel reject) (note "float32"))
  (prim 204 char->integer (arity 1) (full check) (kernel check))
  (prim 205 integer->char (arity 1) (full check) (kernel check) (runtime "0..#x10FFFF"))
  (prim 206 actor-spawn (arity 1) (full check) (kernel reject)
        (note "spawn a lightweight actor running thunk on a fixed one-shot stacklet; returns pid or #f"))
  (prim 207 actor-self  (arity 0) (full allow) (kernel reject)
        (note "return the current actor pid"))
  (prim 208 actor-send! (arity 2) (full check) (kernel reject)
        (note "(actor-send! pid msg): enqueue msg into pid's mailbox; returns #t or #f"))
  (prim 209 actor-recv! (arity 1) (full check) (kernel reject)
        (note "(actor-recv! timeout-ms): pop next msg or suspend current actor (<0 forever, 0 poll, >0 ms)"))
  (prim 210 actor-yield! (arity 0) (full allow) (kernel reject)
        (note "cooperatively yield to the next ready actor"))
  (prim 211 actor-watch-irq! (arity 2) (full check) (kernel reject)
        (note "(actor-watch-irq! pin flags): route GPIO edge IRQs as integer messages to the current actor"))
  (prim 212 %file-open   (arity 2) (full check) (kernel reject)
        (note "(%file-open path mode): open file (0=read, 1=write, 2=append); returns fd or #f"))
  (prim 213 %file-close  (arity 1) (full check) (kernel reject)
        (note "(%file-close fd): close file descriptor; returns #t or #f"))
  (prim 214 %file-read   (arity 2) (full check) (kernel reject)
        (note "(%file-read fd max-len): read up to 512 bytes; returns bytevector (#u8() on EOF) or #f"))
  (prim 215 %file-write  (arity 2) (full check) (kernel reject)
        (note "(%file-write fd data): write up to 512 bytes from string or bytevector; returns count or #f"))
  (prim 216 file-exists? (arity 1) (full check) (kernel reject)
        (note "(file-exists? path): return #t if path exists"))
  (prim 217 delete-file  (arity 1) (full check) (kernel reject)
        (note "(delete-file path): remove file; returns #t or #f"))
  (prim 218 sock-connect (arity 2) (full check) (kernel reject)
        (note "(sock-connect host port): connect TCP socket; returns sd or #f"))
  (prim 219 sock-listen  (arity 2) (full check) (kernel reject)
        (note "(sock-listen port backlog): bind and listen TCP socket; returns sd or #f"))
  (prim 220 sock-accept  (arity 2) (full check) (kernel reject)
        (note "(sock-accept listen-sd timeout-ms): accept TCP client; returns sd or #f"))
  (prim 221 sock-recv    (arity 3) (full check) (kernel reject)
        (note "(sock-recv sd max-len timeout-ms): recv up to 512 bytes; returns bytevector (#u8() on EOF) or #f"))
  (prim 222 sock-send    (arity 2) (full check) (kernel reject)
        (note "(sock-send sd data): send up to 512 bytes from string or bytevector; returns count or #f"))
  (prim 223 sock-close   (arity 1) (full check) (kernel reject)
        (note "(sock-close sd): close socket descriptor; returns #t or #f"))
  (prim 224 pwm-set!     (arity 3) (full check) (kernel reject)
        (note "(pwm-set! ch period-ns pulse-ns): set PWM period/pulse in ns; returns #t or #f"))
  (prim 225 adc-read     (arity 1) (full check) (kernel reject)
        (note "(adc-read ch): read raw integer ADC sample on channel ch; returns int or #f"))
  (prim 226 uart-write!  (arity 2) (full check) (kernel reject)
        (note "(uart-write! port data): write up to 512 bytes from string or bytevector; returns count or #f"))
  (prim 227 uart-read    (arity 3) (full check) (kernel reject)
        (note "(uart-read port max-len timeout-ms): read up to 512 bytes; returns bytevector (#u8() on timeout) or #f"))
  (prim 228 wdt-init!    (arity 1) (full check) (kernel reject)
        (note "(wdt-init! timeout-ms): start hardware watchdog; returns #t or #f"))
  (prim 229 wdt-feed!    (arity 0) (full allow) (kernel reject)
        (note "(wdt-feed!): kick hardware watchdog; returns #t or #f"))
  (prim 230 wifi-connect! (arity 3) (full check) (kernel reject)
        (note "(wifi-connect! ssid pass timeout-ms): join Wi-Fi STA; returns #t or #f"))
  (prim 231 wifi-disconnect! (arity 0) (full allow) (kernel reject)
        (note "(wifi-disconnect!): disconnect Wi-Fi STA; returns #t or #f"))
  (prim 232 wifi-status  (arity 0) (full allow) (kernel reject)
        (note "(wifi-status): return 0=down, 1=connecting, 2=connected, or #f"))
  (prim 233 link-send!   (arity 1) (full check) (kernel reject)
        (note "(link-send! data): send up to 240 bytes over the multiplexed app link channel; returns count or #f"))
  (prim 234 link-recv    (arity 1) (full check) (kernel reject)
        (note "(link-recv timeout-ms): receive next app link frame (up to 240 bytes); returns bytevector (#u8() on timeout) or #f"))
  (prim 235 sock-connect-tls (arity 3) (full check) (kernel reject)
        (note "(sock-connect-tls host port ca-pem): connect TLS 1.2+ TCP socket (verify against ca-pem when non-empty); returns sd or #f"))
  (prim 236 eof-object             (arity 0) (full allow) (kernel reject))
  (prim 237 eof-object?            (arity 1) (full allow) (kernel reject))
  (prim 238 port?                  (arity 1) (full allow) (kernel reject))
  (prim 239 input-port?            (arity 1) (full allow) (kernel reject))
  (prim 240 output-port?           (arity 1) (full allow) (kernel reject))
  (prim 241 textual-port?          (arity 1) (full allow) (kernel reject))
  (prim 242 binary-port?           (arity 1) (full allow) (kernel reject))
  (prim 243 input-port-open?       (arity 1) (full check) (kernel reject))
  (prim 244 output-port-open?      (arity 1) (full check) (kernel reject))
  (prim 245 current-input-port     (arity 0) (full allow) (kernel reject))
  (prim 246 current-output-port    (arity 0) (full allow) (kernel reject))
  (prim 247 current-error-port     (arity 0) (full allow) (kernel reject))
  (prim 248 open-input-string      (arity 1) (full check) (kernel reject))
  (prim 249 open-output-string     (arity 0) (full check) (kernel reject))
  (prim 250 get-output-string      (arity 1) (full check) (kernel reject))
  (prim 251 open-input-bytevector  (arity 1) (full check) (kernel reject))
  (prim 252 open-output-bytevector (arity 0) (full check) (kernel reject))
  (prim 253 get-output-bytevector  (arity 1) (full check) (kernel reject))
  (prim 254 %open-file-port        (arity 3) (full check) (kernel reject))
  (prim 255 close-port             (arity 1) (full check) (kernel reject))
  (prim 256 %port-read-char        (arity 1) (full check) (kernel reject))
  (prim 257 %port-peek-char        (arity 1) (full check) (kernel reject))
  (prim 258 %port-write-char       (arity 2) (full check) (kernel reject))
  (prim 259 %port-write-string     (arity 2) (full check) (kernel reject))
  (prim 260 %port-read-u8          (arity 1) (full check) (kernel reject))
  (prim 261 %port-peek-u8          (arity 1) (full check) (kernel reject))
  (prim 262 %port-write-u8         (arity 2) (full check) (kernel reject))
  (prim 263 %port-write-bytevector (arity 2) (full check) (kernel reject))
  (prim 264 current-jiffy          (arity 0) (full allow) (kernel reject))
  (prim 265 jiffies-per-second     (arity 0) (full allow) (kernel reject))
  (prim 266 current-second         (arity 0) (full allow) (kernel reject))
  (prim 267 sin                    (arity 1) (full check) (kernel reject))
  (prim 268 cos                    (arity 1) (full check) (kernel reject))
  (prim 269 tan                    (arity 1) (full check) (kernel reject))
  (prim 270 asin                   (arity 1) (full check) (kernel reject))
  (prim 271 acos                   (arity 1) (full check) (kernel reject))
  (prim 272 %atan1                 (arity 1) (full check) (kernel reject))
  (prim 273 %atan2                 (arity 2) (full check) (kernel reject))
  (prim 274 exp                    (arity 1) (full check) (kernel reject))
  (prim 275 %log1                  (arity 1) (full check) (kernel reject))
  (prim 276 make-rectangular       (arity 2) (full check) (kernel reject))
  (prim 277 make-polar             (arity 2) (full check) (kernel reject))
  (prim 278 real-part              (arity 1) (full check) (kernel reject))
  (prim 279 imag-part              (arity 1) (full check) (kernel reject))
  (prim 280 magnitude              (arity 1) (full check) (kernel reject))
  (prim 281 angle                  (arity 1) (full check) (kernel reject))
  (prim 282 bitwise-and            (arity 2) (full check) (kernel check))
  (prim 283 bitwise-ior            (arity 2) (full check) (kernel check))
  (prim 284 bitwise-xor            (arity 2) (full check) (kernel check))
  (prim 285 bitwise-not            (arity 1) (full check) (kernel check))
  (prim 286 arithmetic-shift       (arity 2) (full check) (kernel check))
  (prim 287 %make-read-error       (arity 2) (full check) (kernel reject))
  (prim 288 symbol->string         (arity 1) (full check) (kernel check))
  (prim 289 string->symbol         (arity 1) (full check) (kernel check))
  (prim 290 random-bytes           (arity 1) (full check) (kernel reject)
        (note "(random-bytes n): return a bytevector of n random bytes (0..512) or #f"))
  (prim 291 random-integer         (arity 1) (full check) (kernel reject)
        (note "(random-integer n): return a uniform random integer in [0, n) for n > 0"))
  (prim 292 nvs-get                (arity 1) (full check) (kernel reject)
        (note "(nvs-get key): read up to 512 bytes from persistent NVS key; returns bytevector or #f"))
  (prim 293 nvs-set!               (arity 2) (full check) (kernel reject)
        (note "(nvs-set! key data): write up to 512 bytes from string or bytevector to NVS key; returns #t or #f"))
  (prim 294 nvs-delete!            (arity 1) (full check) (kernel reject)
        (note "(nvs-delete! key): delete persistent NVS key; returns #t or #f"))
  (prim 295 uptime-ms              (arity 0) (full allow) (kernel reject)
        (note "(uptime-ms): return monotonic uptime in milliseconds (non-negative int32)"))
  (prim 296 sched-me-to-os!        (arity 0) (full allow) (kernel reject)
        (note "(sched-me-to-os!): cooperatively yield the VM thread to the host OS scheduler")))

 ;; ------------------------------------------------------------------
 ;; Helper functions (VM primitives that wrap native libraries).
 ;; Numbered from 128 in the primitive space; 122..127 are reserved.
 ;; Called like primitives (PRIMITIVE_EXT); stack = (pop arity push 1).
 ;; Each helper belongs to a named category; the verifier rejects any
 ;; helper whose category is not enabled for the load.
 ;; Types: int (32-bit exact), handle (opaque learning-state handle),
 ;;        key (int, string, symbol, keyword or bytevector),
 ;;        i8-bytes (bytevector, each byte read as int8),
 ;;        bytes32 (32-byte bytevector), unspec.
 ;; budget: charged in addition to the 1 per instruction; `n' is the
 ;;        array length named in the clause.
 ;; ------------------------------------------------------------------
 (helpers
  (abi-version 2)
  (base 128)
  (categories
   (learn 0 "online-learning state over sonicboom-lite")
   (model 1 "read-only inference over the loaded sonicboom-lite model slot")
   (event 2 "read-only event/verdict input supplied by the host"))
  (learning-state
   "A non-moving, pointer-free region declared per object in the lef
    metadata trailer: (learn OBJ ...), where each OBJ is one of
      (ewma shift)
      (cms width-log2 depth)
      (hist (edge0 edge1 ...))
      (lin n lr-q16 max-step w-min w-max)
    The verifier validates every object and computes the exact region
    size at load time, checking it against learn_max.  The loader
    allocates and initializes all objects (plus a reference copy of the
    same size for snapshots) before any bytecode runs.  Scheme obtains
    opaque handles by 0-based index via %learn-ref (wrapped by
    define-learn in (boom learn)).  The sbl_* structures are rebuilt on
    the C stack for each call, so the region holds data only and its
    bytes depend on the updates alone, not on addresses.
    State hash = BLAKE2s-256 over the whole live region.")
  (helper 128 %learn-ref (arity 1) (args (int index)) (ret handle)
          (category learn) (budget (const 1)) (full allow) (kernel allow)
          (note "return the handle of declared learning object `index'"))
  (helper 129 learn-ewma-update! (arity 2) (args (handle h) (int x)) (ret unspec)
          (category learn) (budget (const 1)) (full allow) (kernel allow)
          (wraps sbl_ewma_update))
  (helper 130 learn-ewma-zscore (arity 2) (args (handle h) (int x)) (ret int)
          (category learn) (note "Q8, saturated to int16 range")
          (budget (const 1)) (full allow) (kernel allow) (wraps sbl_ewma_zscore_q8))
  (helper 131 learn-ewma-mean (arity 1) (args (handle h)) (ret int)
          (category learn) (note "integer part of the Q16 mean")
          (budget (const 1)) (full allow) (kernel allow))
  (helper 132 learn-cms-add! (arity 3) (args (handle h) (key k) (int n)) (ret unspec)
          (category learn) (budget (+ (per depth 1) (per key-bytes 1)))
          (full allow) (kernel allow) (wraps sbl_cms_add))
  (helper 133 learn-cms-query (arity 2) (args (handle h) (key k)) (ret int)
          (category learn) (budget (+ (per depth 1) (per key-bytes 1)))
          (full allow) (kernel allow) (wraps sbl_cms_query))
  (helper 134 learn-cms-freq (arity 2) (args (handle h) (key k)) (ret int)
          (category learn) (note "Q16 rarity, saturated to int32")
          (budget (+ (per depth 1) (per key-bytes 1)))
          (full allow) (kernel allow) (wraps sbl_cms_freq_q16))
  (helper 135 learn-cms-decay! (arity 1) (args (handle h)) (ret unspec)
          (category learn) (budget (per depth*2^width-log2 1))
          (full allow) (kernel allow) (wraps sbl_cms_decay))
  (helper 136 learn-hist-add! (arity 2) (args (handle h) (int x)) (ret unspec)
          (category learn) (budget (per log2-n-edges 1))
          (full allow) (kernel allow) (wraps sbl_hist_add))
  (helper 137 learn-hist-quantile (arity 2) (args (handle h) (int q-q16)) (ret int)
          (category learn) (budget (per n-edges 1))
          (full allow) (kernel allow) (wraps sbl_hist_quantile))
  (helper 138 learn-hist-decay! (arity 1) (args (handle h)) (ret unspec)
          (category learn) (budget (per n-edges 1))
          (full allow) (kernel allow) (wraps sbl_hist_decay))
  (helper 139 learn-lin-score (arity 2) (args (handle h) (i8-bytes x)) (ret int)
          (category learn) (note "Q16, saturated to int32; x must have length n")
          (budget (per n 1)) (full allow) (kernel allow) (wraps sbl_lin_score))
  (helper 140 learn-lin-update! (arity 3) (args (handle h) (i8-bytes x) (int err)) (ret unspec)
          (category learn) (budget (per n 1))
          (full allow) (kernel allow) (wraps sbl_lin_update))
  (helper 141 learn-state-hash (arity 0) (args) (ret bytes32)
          (category learn) (budget (per region-bytes/64 1))
          (full allow) (kernel allow) (wraps sbl_state_hash))
  (helper 142 learn-snapshot! (arity 0) (args) (ret unspec)
          (category learn) (note "copy the live region to the reference area")
          (budget (per region-bytes/64 1)) (full allow) (kernel allow))
  (helper 143 learn-restore! (arity 0) (args) (ret unspec)
          (category learn) (note "copy the reference area back to the live region")
          (budget (per region-bytes/64 1)) (full allow) (kernel allow))
  (helper 144 learn-reference-hash (arity 0) (args) (ret bytes32)
          (category learn) (budget (per region-bytes/64 1))
          (full allow) (kernel allow) (wraps sbl_state_hash))
  (helper 145 model-loaded? (arity 0) (args) (ret bool)
          (category model) (budget (const 1))
          (full allow) (kernel allow)
          (note "true when a verified sonicboom-lite model is attached"))
  (helper 146 model-cost (arity 0) (args) (ret int)
          (category model) (budget (const 1))
          (full allow) (kernel allow) (wraps sbl_cost)
          (note "worst-case MACs of the attached model, clamped to int32"))
  (helper 147 model-hash (arity 0) (args) (ret bytes32)
          (category model) (budget (const 4))
          (full allow) (kernel allow)
          (note "32-byte BLAKE2s package hash of the attached model, or #f"))
  (helper 148 model-choose (arity 1) (args (bytes ctx)) (ret int)
          (category model) (budget (const 100))
          (full allow) (kernel allow) (wraps sbl_choose)
          (note "run the attached model over all outputs; return argmax index"))
  (helper 149 model-choose-ids (arity 2) (args (bytes ctx) (obj option-ids)) (ret int)
          (category model) (budget (const 100))
          (full allow) (kernel allow) (wraps sbl_choose)
          (note "run the attached model over candidate option-ids (list or vector); return argmax index"))
  (helper 150 event-input (arity 0) (args) (ret obj)
          (category event) (budget (const 16))
          (full allow) (kernel allow)
          (note "return the parsed verdict S-expression for the current event, or #f if none"))
  (helper 151 event-input-text (arity 0) (args) (ret bytes)
          (category event) (budget (const 8))
          (full allow) (kernel allow)
          (note "return the raw event input bytes as a bytevector, or #f if none")))

 ;; ------------------------------------------------------------------
 ;; Verifier rules (summary; each instr's verify clause is authoritative)
 ;; ------------------------------------------------------------------
 (verifier
  (decode "every byte of the code segment belongs to exactly one instruction
           reachable from a function start; no instruction crosses the end")
  (cfg "built per function from F_JMP/JMP targets and fall-through;
        terminators: restore, tail calls, HALT")
  (dataflow "abstract state = (depth, pending-prelude stack); must be equal
             at every join; depth <= max_stack(fn) from metadata; depth never
             negative relative to the local base")
  (calls "every CALL-x consumes the innermost pending prelude of this function;
          no prelude may be pending at a terminator")
  (functions "function starts come from metadata; every CALL_PROC target, proc
              literal entry and closure entry must be one of them")
  (whitelist "PRIMITIVE, PRIMITIVE_EXT and primitive literals checked against
              the tier's allowed primitives and enabled helper categories")
  (learning-state "every object in (learn ...) is validated at load, total
                   region size <= learn_max, and any learn-category helper
                   requires at least one declared learning object")
  (global-stack "if the call graph (CALL_PROC + proc literals + closures,
                 conservatively) is acyclic, compute max total stack and
                 preallocate; otherwise rely on the runtime call-depth limit,
                 stack bound = depth_limit * max frame"))
 )
