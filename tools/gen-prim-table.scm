;; SPDX-License-Identifier: GPL-2.0-or-later
;; Copyright (C) 2026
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
;;; Generate primitive tables from spec/isa-spec.scm.
;;;
;;;   guile tools/gen-prim-table.scm spec/isa-spec.scm c     > core/prim_table.h
;;;   guile tools/gen-prim-table.scm spec/isa-spec.scm laco  > .../laco/prim-helpers.scm
;;;
;;; The spec is the single source of truth: the VM's verifier tables and
;;; laco's helper registrations both come from here.

(use-modules (ice-9 format)
             (ice-9 match)
             (srfi srfi-1))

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

(define (helper-categories spec)
  ;; ((name bit desc) ...) from (helpers (categories ...))
  (let ((c (assq 'categories (section spec 'helpers))))
    (if c (cdr c) '())))

(define (c-ident-upper sym)
  (string-map (lambda (ch) (if (char=? ch #\-) #\_ (char-upcase ch)))
              (symbol->string sym)))

(define (gen-c spec)
  (let* ((entries (all-entries spec))
         (cats (helper-categories spec))
         (cat-id (lambda (sym)
                   (let ((c (assq sym cats)))
                     (unless c (error "unknown helper category" sym))
                     (+ 1 (cadr c)))))
         (n (+ 1 (apply max (map car entries))))
         (arity (make-vector n 0))
         (tier (make-vector n 0))
         (hcat (make-vector n 0))
         (name (make-vector n "reserved")))
    (for-each
     (match-lambda
       ((pn nm cl)
        (vector-set! arity pn (field 'arity cl 0))
        (vector-set! name pn (symbol->string nm))
        (let ((cat (field 'category cl #f)))
          (when cat
            (vector-set! hcat pn (cat-id cat))))
        (vector-set! tier pn
                     (logior (if (allowed? (field 'full cl 'reject)) 1 0)
                             (if (allowed? (field 'kernel cl 'reject)) 2 0)))))
     entries)
    (display "/* SPDX-License-Identifier: GPL-2.0-or-later */\n")
    (display "/*\n")
    (display " * Copyright (C) 2026-2027\n")
    (display " *     \"Mu Lei\" known as \"NalaGinrut\" <roy@hardenedlinux.org>\n")
    (display " *\n")
    (display " * Animula-NG is free software: you can redistribute it and/or modify\n")
    (display " * it under the terms of the GNU General Public License as published\n")
    (display " * by the Free Software Foundation, either version 2 of the License,\n")
    (display " * or (at your option) any later version.\n")
    (display " *\n")
    (display " * Animula-NG is distributed in the hope that it will be useful,\n")
    (display " * but WITHOUT ANY WARRANTY; without even the implied warranty of\n")
    (display " * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the\n")
    (display " * GNU General Public License for more details.\n")
    (display " *\n")
    (display " * You should have received a copy of the GNU General Public License\n")
    (display " * along with this program.  If not, see <http://www.gnu.org/licenses/>.\n")
    (display " */\n")
    (display "/* Generated from spec/isa-spec.scm by tools/gen-prim-table.scm.\n")
    (display " * Do not edit by hand. */\n")
    (display "#ifndef ANIMULA_PRIM_TABLE_H\n#define ANIMULA_PRIM_TABLE_H\n\n")
    (format #t "#define AN_PRIM_COUNT ~au\n" n)
    (format #t "#define AN_HELPER_BASE ~au\n" (field 'base (section spec 'helpers) n))
    (format #t "#define AN_HELPER_ABI ~au\n"
            (field 'abi-version (section spec 'helpers) 0))
    (format #t "#define AN_HCAT_COUNT ~au\n" (length cats))
    (for-each
     (match-lambda
       ((sym bit _desc)
        (let ((u (c-ident-upper sym)))
          (format #t "#define AN_HCAT_ID_~a ~au\n" u (+ 1 bit))
          (format #t "#define AN_HCAT_~a (1u << ~au)\n" u bit))))
     cats)
    (format #t "#define AN_HCAT_ALL 0x~xu\n\n"
            (let loop ((cs cats) (m 0))
              (if (null? cs) m (loop (cdr cs) (logior m (ash 1 (cadar cs)))))))
    (display "/* bit 0: accepted in the full tier, bit 1: in the kernel tier */\n")
    (display "static const uint8_t an_prim_tier[AN_PRIM_COUNT] = {\n")
    (let loop ((i 0))
      (when (< i n)
        (format #t "  ~a, /* ~a ~a */\n"
                (vector-ref tier i) i (vector-ref name i))
        (loop (+ i 1))))
    (display "};\n\n")
    (display "/* 0: not a categorized helper; otherwise 1 + category bit index */\n")
    (display "static const uint8_t an_prim_hcat[AN_PRIM_COUNT] = {\n")
    (let loop ((i 0))
      (when (< i n)
        (format #t "  ~a,~a" (vector-ref hcat i)
                (if (= 0 (modulo (+ i 1) 16)) "\n" ""))
        (loop (+ i 1))))
    (display "\n};\n\n")
    (display "static const char *const an_hcat_name[AN_HCAT_COUNT] = {\n")
    (for-each
     (match-lambda
       ((sym _bit _desc)
        (format #t "  ~s,\n" (symbol->string sym))))
     (sort cats (lambda (a b) (< (cadr a) (cadr b)))))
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
        (cats (helper-categories spec))
        (core (filter (lambda (r) (>= (cadr r) *laco-core-base*))
                      (rows spec 'primitives 'prim))))
    (display ";;; SPDX-License-Identifier: GPL-3.0-or-later\n")
    (display ";;; Generated from animula-ng spec/isa-spec.scm by\n")
    (display ";;; tools/gen-prim-table.scm.  Do not edit by hand.\n\n")
    (display "(define-module (laco prim-helpers)\n")
    (display "  #:export (*helper-abi* *helper-base* *helper-categories*\n")
    (display "            *helper-primitives* *core-primitives*))\n\n")
    (format #t "(define *helper-abi* ~a)\n"
            (field 'abi-version (section spec 'helpers) 0))
    (format #t "(define *helper-base* ~a)\n\n"
            (field 'base (section spec 'helpers) 0))
    (display ";; ((category-name helper-name ...) ...)\n")
    (display "(define *helper-categories*\n  '(")
    (for-each
     (match-lambda
       ((sym _bit _desc)
        (let ((names (filter-map
                      (match-lambda
                        (('helper _pn nm cl ...)
                         (and (eq? (field 'category cl #f) sym) nm)))
                      helpers)))
          (format #t "~%    (~a~{ ~a~})" sym names))))
     (sort cats (lambda (a b) (< (cadr a) (cadr b)))))
    (display "))\n\n")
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
