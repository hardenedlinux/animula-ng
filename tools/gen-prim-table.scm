;;; SPDX-License-Identifier: GPL-2.0-or-later
;;; Generate primitive tables from spec/isa-spec.scm.
;;;
;;;   guile tools/gen-prim-table.scm spec/isa-spec.scm c     > core/prim_table.h
;;;   guile tools/gen-prim-table.scm spec/isa-spec.scm laco  > .../laco/prim-helpers.scm
;;;
;;; The spec is the single source of truth: the VM's verifier tables and
;;; laco's helper registrations both come from here.

(use-modules (ice-9 match))

(define (field key clauses default)
  (let ((c (assq key clauses)))
    (if c (cadr c) default)))

(define (allowed? treatment)
  ;; allow / check => accepted by the verifier; anything else => rejected
  (and (symbol? treatment) (memq treatment '(allow check)) #t))

(define (section spec name)
  (let ((s (assq name (cdr spec))))
    (if s (cdr s) '())))

(define (rows spec sect tag)
  (filter (lambda (x) (and (pair? x) (eq? (car x) tag))) (section spec sect)))

;; ((pn name clauses) ...) for primitives and helpers together
(define (all-entries spec)
  (append
   (map (lambda (r) (match r (('prim pn nm cl ...) (list pn nm cl))))
        (rows spec 'primitives 'prim))
   (map (lambda (r) (match r (('helper pn nm cl ...) (list pn nm cl))))
        (rows spec 'helpers 'helper))))

(define (gen-c spec)
  (let* ((entries (all-entries spec))
         (n (+ 1 (apply max (map car entries))))
         (arity (make-vector n 0))
         (tier (make-vector n 0))
         (load (make-vector n 0))
         (name (make-vector n "reserved")))
    (for-each
     (match-lambda
       ((pn nm cl)
        (vector-set! arity pn (field 'arity cl 0))
        (vector-set! name pn (symbol->string nm))
        (vector-set! load pn (if (eq? (field 'phase cl #f) 'load) 1 0))
        (vector-set! tier pn
                     (logior (if (allowed? (field 'full cl 'reject)) 1 0)
                             (if (allowed? (field 'kernel cl 'reject)) 2 0)))))
     entries)
    (display "/* SPDX-License-Identifier: GPL-2.0-or-later */\n")
    (display "/* Generated from spec/isa-spec.scm by tools/gen-prim-table.scm.\n")
    (display " * Do not edit by hand. */\n")
    (display "#ifndef ANIMULA_PRIM_TABLE_H\n#define ANIMULA_PRIM_TABLE_H\n\n")
    (format #t "#define AN_PRIM_COUNT ~au\n" n)
    (format #t "#define AN_HELPER_BASE ~au\n" (field 'base (section spec 'helpers) n))
    (format #t "#define AN_HELPER_ABI ~au\n\n"
            (field 'abi-version (section spec 'helpers) 0))
    (display "/* bit 0: accepted in the full tier, bit 1: in the kernel tier,\n")
    (display " * bit 2: load phase only */\n")
    (display "static const uint8_t an_prim_tier[AN_PRIM_COUNT] = {\n")
    (let loop ((i 0))
      (when (< i n)
        (format #t "  ~a, /* ~a ~a */\n"
                (logior (vector-ref tier i) (* 4 (vector-ref load i)))
                i (vector-ref name i))
        (loop (+ i 1))))
    (display "};\n\n")
    (display "static const uint8_t an_prim_arity[AN_PRIM_COUNT] = {\n")
    (let loop ((i 0))
      (when (< i n)
        (format #t "  ~a,~a" (vector-ref arity i)
                (if (= 0 (modulo (+ i 1) 16)) "\n" ""))
        (loop (+ i 1))))
    (display "\n};\n\n")
    (display "static const char *const an_prim_name[AN_PRIM_COUNT] = {\n")
    (let loop ((i 0))
      (when (< i n)
        (format #t "  ~s,\n" (vector-ref name i))
        (loop (+ i 1))))
    (display "};\n\n#endif\n")))

(define *laco-core-base* 192) ; primitives from here on are generated for laco too

(define (gen-laco spec)
  (let ((helpers (rows spec 'helpers 'helper))
        (core (filter (lambda (r) (>= (cadr r) *laco-core-base*))
                      (rows spec 'primitives 'prim))))
    (display ";;; SPDX-License-Identifier: GPL-3.0-or-later\n")
    (display ";;; Generated from animula-ng spec/isa-spec.scm by\n")
    (display ";;; tools/gen-prim-table.scm.  Do not edit by hand.\n\n")
    (display "(define-module (laco prim-helpers)\n")
    (display "  #:export (*helper-abi* *helper-base* *helper-primitives*\n")
    (display "            *core-primitives*))\n\n")
    (format #t "(define *helper-abi* ~a)\n"
            (field 'abi-version (section spec 'helpers) 0))
    (format #t "(define *helper-base* ~a)\n\n"
            (field 'base (section spec 'helpers) 0))
    (display ";; (number name arity (arg-type ...) return-type)\n")
    (display "(define *helper-primitives*\n  '(")
    (for-each
     (match-lambda
       (('helper pn nm cl ...)
        (format #t "~%    (~a ~a ~a ~s ~a)" pn nm (field 'arity cl 0)
                (map car (or (assq-ref cl 'args) '()))
                (field 'ret cl 'unspec))))
     helpers)
    (display "))\n\n")
    (display ";; VM primitives numbered from 192 (R7RS support): (number name arity)\n")
    (display "(define *core-primitives*\n  '(")
    (for-each
     (match-lambda
       (('prim pn nm cl ...)
        (format #t "~%    (~a ~a ~a)" pn nm (field 'arity cl 0))))
     core)
    (display "))\n")))

(define (main args)
  (match args
    ((_ file mode)
     (let ((spec (call-with-input-file file read)))
       (cond
        ((string=? mode "c") (gen-c spec))
        ((string=? mode "laco") (gen-laco spec))
        (else (error "mode must be c or laco" mode)))))
    ((_ file) (main (list #f file "c")))
    (else (error "usage: gen-prim-table.scm SPEC [c|laco]"))))

(main (command-line))
