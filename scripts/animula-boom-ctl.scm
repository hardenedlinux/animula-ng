#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
exec guile --no-auto-compile -e main -s "$0" "$@"
!#

;;; animula-boom-ctl.scm -- Guile 3 development and operations CLI for
;;; animula-boom. Uses plain open/read/write/close only (no ioctl) and speaks
;;; native S-expressions with /dev/animula-boom.

(use-modules (ice-9 format)
             (ice-9 match)
             (ice-9 rdelim)
             (rnrs bytevectors)
             (rnrs io ports))

(define *default-ctl-dev* "/dev/animula-boom-ctl")
(define *default-model-dev* "/dev/animula-boom-model")
(define *default-query-dev* "/dev/animula-boom")
(define *default-sysfs-dir* "/sys/kernel/animula-boom")

(define *max-lef-bytes* (* 256 1024))
(define *stream-chunk* (* 64 1024))
(define *query-max* 512)

(define (usage port)
  (display "Usage:\n" port)
  (display "  animula-boom-ctl.scm load-policy <file.lef> [ctl-dev]\n" port)
  (display "  animula-boom-ctl.scm load-model  <file.sbl> [model-dev]\n" port)
  (display "  animula-boom-ctl.scm query       <sexp>     [query-dev]\n" port)
  (display "  animula-boom-ctl.scm ping        [arg]      [query-dev]\n" port)
  (display "  animula-boom-ctl.scm status      [sysfs-dir]\n" port))

(define (die fmt . args)
  (apply format (current-error-port)
         (string-append "animula-boom-ctl: " fmt "\n")
         args)
  (exit 1))

(define (print-last-error sysfs-dir)
  (let ((path (string-append sysfs-dir "/last_error")))
    (catch #t
      (lambda ()
        (let ((s (call-with-input-file path
                   (lambda (p) (string-trim-both (get-string-all p))))))
          (unless (string-null? s)
            (format (current-error-port)
                    "animula-boom-ctl: kernel last_error: ~a\n" s))))
      (lambda _ #f))))

(define (read-file-bv path max-bytes)
  (catch 'system-error
    (lambda ()
      (let* ((st (stat path))
             (sz (stat:size st)))
        (unless (eq? (stat:type st) 'regular)
          (die "'~a' is not a regular file" path))
        (when (or (<= sz 0) (> sz max-bytes))
          (die "'~a' size ~a out of range (1..~a bytes)" path sz max-bytes))
        (call-with-input-file path
          (lambda (p)
            (let ((bv (get-bytevector-all p)))
              (when (eof-object? bv)
                (die "'~a' is empty" path))
              bv))
          #:binary #t)))
    (lambda (key func fmt args data)
      (die "read '~a': ~a" path (strerror (car data))))))

(define (cmd-load-policy path dev)
  ;; /dev/animula-boom-ctl requires one complete .lef in a single write().
  (let ((bv (read-file-bv path *max-lef-bytes*)))
    (catch 'system-error
      (lambda ()
        (let ((p (open-file dev "wb")))
          (setvbuf p 'none)
          (put-bytevector p bv)
          (close-port p)))
      (lambda (key func fmt args data)
        (format (current-error-port)
                "animula-boom-ctl: write '~a': ~a\n"
                dev (strerror (car data)))
        (print-last-error *default-sysfs-dir*)
        (exit 1)))))

(define (cmd-load-model path dev)
  ;; /dev/animula-boom-model accepts streaming chunks; close() triggers
  ;; kernel flush(), verification, and RCU hot-swap.
  (let ((buf (make-bytevector *stream-chunk*))
        (in #f)
        (out #f))
    (catch 'system-error
      (lambda ()
        (let ((st (stat path)))
          (unless (and (eq? (stat:type st) 'regular) (> (stat:size st) 0))
            (die "'~a' must be a non-empty regular file" path)))
        (set! in (open-file path "rb"))
        (set! out (open-file dev "wb"))
        (setvbuf out 'none)
        (let loop ()
          (let ((n (get-bytevector-n! in buf 0 *stream-chunk*)))
            (unless (eof-object? n)
              (put-bytevector out buf 0 n)
              (loop))))
        (close-port in)
        (set! in #f)
        (let ((p out))
          (set! out #f)
          (close-port p)))
      (lambda (key func fmt args data)
        (when in (catch #t (lambda () (close-port in)) (lambda _ #f)))
        (when out (catch #t (lambda () (close-port out)) (lambda _ #f)))
        (format (current-error-port)
                "animula-boom-ctl: load-model '~a' -> '~a': ~a\n"
                path dev (strerror (car data)))
        (print-last-error *default-sysfs-dir*)
        (exit 1)))))

(define (cmd-query sexp dev)
  (let ((bv (string->utf8 sexp)))
    (when (or (= (bytevector-length bv) 0)
              (> (bytevector-length bv) *query-max*))
      (die "query length ~a out of range (1..~a)"
           (bytevector-length bv) *query-max*))
    (catch 'system-error
      (lambda ()
        (let ((p (open-file dev "r+b")))
          (setvbuf p 'none)
          (put-bytevector p bv)
          (let ((reply (get-bytevector-some p)))
            (close-port p)
            (unless (eof-object? reply)
              (let ((s (utf8->string reply)))
                (display s)
                (unless (string-suffix? "\n" s)
                  (newline)))))))
      (lambda (key func fmt args data)
        (die "query '~a': ~a" dev (strerror (car data)))))))

(define (cmd-status sysfs-dir)
  (let ((failed #f))
    (for-each
     (lambda (attr)
       (let ((path (string-append sysfs-dir "/" attr)))
         (catch 'system-error
           (lambda ()
             (let ((v (call-with-input-file path
                        (lambda (p) (string-trim-both (get-string-all p))))))
               (format #t "~a: ~a\n" attr v)))
           (lambda (key func fmt args data)
             (set! failed #t)
             (format (current-error-port)
                     "animula-boom-ctl: read '~a': ~a\n"
                     path (strerror (car data)))))))
     '("version" "status" "last_error"))
    (when failed (exit 1))))

(define (main args)
  (match (cdr args)
    ((or () ("-h") ("--help"))
     (usage (if (null? (cdr args)) (current-error-port) (current-output-port)))
     (exit (if (null? (cdr args)) 2 0)))
    (("load-policy" path)
     (cmd-load-policy path *default-ctl-dev*))
    (("load-policy" path dev)
     (cmd-load-policy path dev))
    (("load-model" path)
     (cmd-load-model path *default-model-dev*))
    (("load-model" path dev)
     (cmd-load-model path dev))
    (("query" sexp)
     (cmd-query sexp *default-query-dev*))
    (("query" sexp dev)
     (cmd-query sexp dev))
    (("ping")
     (cmd-query "(ping)" *default-query-dev*))
    (("ping" arg)
     (cmd-query (format #f "(ping ~a)" arg) *default-query-dev*))
    (("ping" arg dev)
     (cmd-query (format #f "(ping ~a)" arg) dev))
    (("status")
     (cmd-status *default-sysfs-dir*))
    (("status" dir)
     (cmd-status dir))
    ((cmd . _)
     (format (current-error-port) "animula-boom-ctl: unknown or invalid command '~a'\n" cmd)
     (usage (current-error-port))
     (exit 2))))
