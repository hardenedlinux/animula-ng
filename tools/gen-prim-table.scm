;;; SPDX-License-Identifier: GPL-2.0-or-later
;;; Generate core/prim_table.h from spec/isa-spec.scm.
;;; Usage: guile tools/gen-prim-table.scm spec/isa-spec.scm > core/prim_table.h

(use-modules (ice-9 match))

(define (field key clauses default)
  (let ((c (assq key clauses)))
    (if c (cadr c) default)))

(define (allowed? treatment)
  ;; allow / check => accepted by the verifier; anything else => rejected
  (and (symbol? treatment) (memq treatment '(allow check)) #t))

(define (main file)
  (let* ((spec (call-with-input-file file read))
         (prims (or (assq 'primitives (cdr spec))
                    (error "no (primitives ...) in spec")))
         (rows (filter (lambda (x) (and (pair? x) (eq? (car x) 'prim)))
                       (cdr prims)))
         (max-pn (apply max (map cadr rows)))
         (n (+ max-pn 1))
         (arity (make-vector n 0))
         (tier (make-vector n 0))
         (name (make-vector n "reserved")))
    (for-each
     (lambda (row)
       (match row
         (('prim pn nm clauses ...)
          (vector-set! arity pn (field 'arity clauses 0))
          (vector-set! name pn (symbol->string nm))
          (vector-set! tier pn
                       (logior (if (allowed? (field 'full clauses 'reject)) 1 0)
                               (if (allowed? (field 'kernel clauses 'reject)) 2 0))))))
     rows)
    (display "/* SPDX-License-Identifier: GPL-2.0-or-later */\n")
    (display "/* Generated from spec/isa-spec.scm by tools/gen-prim-table.scm.\n")
    (display " * Do not edit by hand. */\n")
    (display "#ifndef ANIMULA_PRIM_TABLE_H\n#define ANIMULA_PRIM_TABLE_H\n\n")
    (format #t "#define AN_PRIM_COUNT ~au\n\n" n)
    (display "/* bit 0: accepted in the full tier, bit 1: in the kernel tier */\n")
    (display "static const uint8_t an_prim_tier[AN_PRIM_COUNT] = {\n")
    (let loop ((i 0))
      (when (< i n)
        (format #t "  ~a, /* ~a ~a */\n" (vector-ref tier i) i (vector-ref name i))
        (loop (+ i 1))))
    (display "};\n\n")
    (display "static const uint8_t an_prim_arity[AN_PRIM_COUNT] = {\n")
    (let loop ((i 0))
      (when (< i n)
        (format #t "  ~a,~a" (vector-ref arity i) (if (= 0 (modulo (+ i 1) 16)) "\n" ""))
        (loop (+ i 1))))
    (display "\n};\n\n")
    (display "static const char *const an_prim_name[AN_PRIM_COUNT] = {\n")
    (let loop ((i 0))
      (when (< i n)
        (format #t "  ~s,\n" (vector-ref name i))
        (loop (+ i 1))))
    (display "};\n\n#endif\n")))

(main (cadr (command-line)))
