#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
exec guile --no-auto-compile -e main -s "$0" "$@"
!#
;;; Zero-dependency GNU Guile host CLI for the Animula Alonzo board.
;;;
;;; Speaks the unified 0xA1 0x5A framed protocol used over both USB and BLE:
;;;   cmd <sexp>               Send a Lisp Listener command (e.g. '(info)')
;;;   upload <file.lef>        Persistently write .lef to /SD: (kind=0)
;;;   run-ram <file.lef>       Execute .lef from RAM without touching /SD: (kind=2)
;;;   eval <scheme-expr>       Compile with local laco and execute in RAM (kind=2)
;;;   upload-fw <firmware.bin> Stage /SD:/firmware.bin for Maker Bootloader (kind=1)

(use-modules (rnrs bytevectors)
             (ice-9 binary-ports)
             (ice-9 match))

(define MAGIC0 #xA1)
(define MAGIC1 #x5A)
(define MAX-PAYLOAD 240)
(define CHUNK-SIZE 200)

(define FT-CONSOLE-TX #x01)
(define FT-CONSOLE-RX #x02)
(define FT-XFER-BEGIN #x10)
(define FT-XFER-DATA #x11)
(define FT-XFER-END #x12)
(define FT-XFER-ABORT #x13)
(define FT-ACK #x80)
(define FT-NAK #x81)

(define KIND-LEF-SD 0)
(define KIND-FIRMWARE 1)
(define KIND-LEF-RAM 2)

;; ------------------------------------------------------------------
;; Bytevector helpers (pure R6RS)
;; ------------------------------------------------------------------

(define (bv-slice bv start end)
  (let* ((n (- end start))
         (out (make-bytevector n)))
    (when (> n 0)
      (bytevector-copy! bv start out 0 n))
    out))

(define (bv-append . bvs)
  (let* ((total (let loop ((xs bvs) (acc 0))
                  (if (null? xs)
                      acc
                      (loop (cdr xs) (+ acc (bytevector-length (car xs)))))))
         (out (make-bytevector total)))
    (let loop ((xs bvs) (off 0))
      (unless (null? xs)
        (let* ((b (car xs))
               (n (bytevector-length b)))
          (when (> n 0)
            (bytevector-copy! b 0 out off n))
          (loop (cdr xs) (+ off n)))))
    out))

(define (bv-equal? a b)
  (equal? a b))

;; ------------------------------------------------------------------
;; CRC16-CCITT-FALSE and CRC32 (IEEE 802.3)
;; ------------------------------------------------------------------

(define (crc16-ccitt bv)
  (let ((len (bytevector-length bv)))
    (let loop-byte ((i 0) (crc #xFFFF))
      (if (>= i len)
          crc
          (let ((c0 (logxor crc (ash (bytevector-u8-ref bv i) 8))))
            (let loop-bit ((bit 0) (c c0))
              (if (>= bit 8)
                  (loop-byte (+ i 1) c)
                  (let ((next (if (not (zero? (logand c #x8000)))
                                  (logand (logxor (ash c 1) #x1021) #xFFFF)
                                  (logand (ash c 1) #xFFFF))))
                    (loop-bit (+ bit 1) next)))))))))

(define (crc32-ieee bv)
  (let ((len (bytevector-length bv)))
    (let loop-byte ((i 0) (crc #xFFFFFFFF))
      (if (>= i len)
          (logand (logxor crc #xFFFFFFFF) #xFFFFFFFF)
          (let ((c0 (logxor crc (bytevector-u8-ref bv i))))
            (let loop-bit ((bit 0) (c c0))
              (if (>= bit 8)
                  (loop-byte (+ i 1) c)
                  (let ((next (if (not (zero? (logand c 1)))
                                  (logxor (ash c -1) #xEDB88320)
                                  (ash c -1))))
                    (loop-bit (+ bit 1) (logand next #xFFFFFFFF))))))))))

;; ------------------------------------------------------------------
;; Binary frame codec (0xA1 0x5A)
;; ------------------------------------------------------------------

(define (encode-frame ftype seq payload)
  (let ((plen (bytevector-length payload)))
    (when (> plen MAX-PAYLOAD)
      (error "payload too large" plen))
    (let* ((body-len (+ 4 plen))
           (body (make-bytevector body-len)))
      (bytevector-u8-set! body 0 ftype)
      (bytevector-u8-set! body 1 (logand seq #xFF))
      (bytevector-u16-set! body 2 plen (endianness little))
      (when (> plen 0)
        (bytevector-copy! payload 0 body 4 plen))
      (let* ((crc (crc16-ccitt body))
             (wire (make-bytevector (+ 2 body-len 2))))
        (bytevector-u8-set! wire 0 MAGIC0)
        (bytevector-u8-set! wire 1 MAGIC1)
        (bytevector-copy! body 0 wire 2 body-len)
        (bytevector-u16-set! wire (+ 2 body-len) crc (endianness little))
        wire))))

;; Decoder state: 1-element vector holding unconsumed bytes.
(define (make-decoder)
  (vector #vu8()))

(define (decoder-feed! dec chunk)
  (let loop ((buf (bv-append (vector-ref dec 0) chunk))
             (frames '())
             (plain '()))
    (let ((len (bytevector-length buf)))
      (cond
       ((= len 0)
        (vector-set! dec 0 #vu8())
        (values (reverse frames) (u8-list->bytevector (reverse plain))))
       ((not (= (bytevector-u8-ref buf 0) MAGIC0))
        (loop (bv-slice buf 1 len)
              frames
              (cons (bytevector-u8-ref buf 0) plain)))
       ((< len 2)
        (vector-set! dec 0 buf)
        (values (reverse frames) (u8-list->bytevector (reverse plain))))
       ((not (= (bytevector-u8-ref buf 1) MAGIC1))
        (loop (bv-slice buf 2 len)
              frames
              (cons (bytevector-u8-ref buf 1)
                    (cons (bytevector-u8-ref buf 0) plain))))
       ((< len 6)
        (vector-set! dec 0 buf)
        (values (reverse frames) (u8-list->bytevector (reverse plain))))
       (else
        (let ((flen (bytevector-u16-ref buf 4 (endianness little))))
          (cond
           ((> flen MAX-PAYLOAD)
            (loop (bv-slice buf 1 len) frames plain))
           ((< len (+ 6 flen 2))
            (vector-set! dec 0 buf)
            (values (reverse frames) (u8-list->bytevector (reverse plain))))
           (else
            (let* ((body (bv-slice buf 2 (+ 6 flen)))
                   (got-crc (bytevector-u16-ref buf (+ 6 flen) (endianness little)))
                   (rest (bv-slice buf (+ 6 flen 2) len)))
              (if (= (crc16-ccitt body) got-crc)
                  (let ((ftype (bytevector-u8-ref body 0))
                        (seq (bytevector-u8-ref body 1))
                        (payload (bv-slice body 4 (+ 4 flen))))
                    (loop rest
                          (cons (list ftype seq payload) frames)
                          plain))
                  (loop rest frames plain)))))))))))

;; ------------------------------------------------------------------
;; Serial link (stty raw + core select)
;; ------------------------------------------------------------------

(define (now-sec)
  (/ (exact->inexact (get-internal-real-time))
     internal-time-units-per-second))

(define (select-read? port timeout-sec)
  (let* ((t (max 0.0 timeout-sec))
         (secs (inexact->exact (floor t)))
         (usecs (inexact->exact (floor (* (- t secs) 1000000))))
         (res (select (list port) '() '() secs usecs)))
    (not (null? (car res)))))

(define (configure-serial port-path)
  (let ((rc (status:exit-val
             (system* "stty" "-F" port-path "115200" "raw"
                      "-echo" "-echoe" "-echok" "-echoctl" "-echoke"
                      "-icanon" "-isig" "-ixon" "-ixoff" "-icrnl" "-onlcr"
                      "min" "0" "time" "1"))))
    (unless (and rc (= rc 0))
      (error "failed to configure serial port with stty" port-path))))

(define (open-serial port-path)
  (configure-serial port-path)
  (let ((p (open-file port-path "r+b")))
    (setvbuf p 'none)
    (vector p (make-decoder) 0)))

(define (serial-port s) (vector-ref s 0))
(define (serial-dec s) (vector-ref s 1))
(define (serial-seq s) (vector-ref s 2))
(define (serial-seq-set! s v) (vector-set! s 2 (logand v #xFF)))

(define (close-serial s)
  (close-port (serial-port s)))

(define (serial-send! s ftype payload)
  (let* ((seq (serial-seq s))
         (pkt (encode-frame ftype seq payload))
         (p (serial-port s)))
    (serial-seq-set! s (+ seq 1))
    (put-bytevector p pkt)
    (force-output p)
    seq))

(define (write-stdout-bv bv)
  (when (> (bytevector-length bv) 0)
    (put-bytevector (current-output-port) bv)
    (force-output (current-output-port))))

(define (wait-ack! s ref-seq timeout-sec)
  (let ((deadline (+ (now-sec) timeout-sec))
        (p (serial-port s))
        (dec (serial-dec s)))
    (let loop ()
      (let ((rem (- deadline (now-sec))))
        (when (<= rem 0.0)
          (error "timed out waiting for ACK" ref-seq))
        (if (select-read? p rem)
            (let ((chunk (get-bytevector-some p)))
              (if (eof-object? chunk)
                  (error "serial port closed while waiting for ACK")
                  (call-with-values (lambda () (decoder-feed! dec chunk))
                    (lambda (frames _plain)
                      (let check ((fs frames))
                        (if (null? fs)
                            (loop)
                            (match (car fs)
                              ((ftype _seq payload)
                               (cond
                                ((= ftype FT-CONSOLE-TX)
                                 (write-stdout-bv payload)
                                 (check (cdr fs)))
                                ((and (or (= ftype FT-ACK) (= ftype FT-NAK))
                                      (>= (bytevector-length payload) 2)
                                      (= (bytevector-u8-ref payload 0) ref-seq))
                                 (if (= ftype FT-ACK)
                                     #t
                                     (error "device NAK"
                                            (list 'seq ref-seq
                                                  'status (bytevector-u8-ref payload 1)))))
                                (else (check (cdr fs))))))))))))
            (loop))))))

(define (drain-console! s timeout-sec idle-gap)
  (let ((deadline (+ (now-sec) timeout-sec))
        (p (serial-port s))
        (dec (serial-dec s)))
    (let loop ((got-any #f) (last-rx (now-sec)))
      (let ((rem (- deadline (now-sec))))
        (when (> rem 0.0)
          (if (select-read? p (min 0.1 rem))
              (let ((chunk (get-bytevector-some p)))
                (if (eof-object? chunk)
                    #t
                    (call-with-values (lambda () (decoder-feed! dec chunk))
                      (lambda (frames _plain)
                        (let ((saw #f))
                          (for-each
                           (lambda (f)
                             (match f
                               ((ftype _seq payload)
                                (when (= ftype FT-CONSOLE-TX)
                                  (write-stdout-bv payload)
                                  (set! saw #t)))))
                           frames)
                          (if saw
                              (loop #t (now-sec))
                              (loop got-any last-rx)))))))
              (unless (and got-any (>= (- (now-sec) last-rx) idle-gap))
                (loop got-any last-rx))))))))

;; ------------------------------------------------------------------
;; High-level operations
;; ------------------------------------------------------------------

(define (read-file-bv path)
  (call-with-input-file path
    (lambda (p)
      (let ((bv (get-bytevector-all p)))
        (if (eof-object? bv) #vu8() bv)))
    #:binary #t))

(define (do-transfer! s kind data name)
  (let* ((name-bv (string->utf8 name))
         (nlen (bytevector-length name-bv))
         (total (bytevector-length data))
         (begin-bv (make-bytevector (+ 6 nlen))))
    (bytevector-u8-set! begin-bv 0 kind)
    (bytevector-u32-set! begin-bv 1 total (endianness little))
    (bytevector-u8-set! begin-bv 5 nlen)
    (when (> nlen 0)
      (bytevector-copy! name-bv 0 begin-bv 6 nlen))
    (wait-ack! s (serial-send! s FT-XFER-BEGIN begin-bv) 5.0)
    (let loop ((off 0))
      (when (< off total)
        (let* ((end (min total (+ off CHUNK-SIZE)))
               (clen (- end off))
               (pkt (make-bytevector (+ 4 clen))))
          (bytevector-u32-set! pkt 0 off (endianness little))
          (bytevector-copy! data off pkt 4 clen)
          (wait-ack! s (serial-send! s FT-XFER-DATA pkt) 5.0)
          (loop end))))
    (let ((end-bv (make-bytevector 4)))
      (bytevector-u32-set! end-bv 0 (crc32-ieee data) (endianness little))
      (wait-ack! s (serial-send! s FT-XFER-END end-bv) 10.0))))

(define (compile-scheme-expr expr laco-bin)
  (let ((td (mkdtemp "/tmp/alonzo-eval-XXXXXX")))
    (dynamic-wind
      (lambda () #f)
      (lambda ()
        (let ((scm-path (string-append td "/eval.scm"))
              (lef-path (string-append td "/eval.lef")))
          (call-with-output-file scm-path
            (lambda (p)
              (display expr p)
              (newline p)))
          (let ((rc (status:exit-val
                     (system* laco-bin "-o" lef-path scm-path))))
            (unless (and rc (= rc 0))
              (error "laco compilation failed" rc))
            (read-file-bv lef-path))))
      (lambda ()
        (let ((scm-path (string-append td "/eval.scm"))
              (lef-path (string-append td "/eval.lef")))
          (when (file-exists? scm-path) (delete-file scm-path))
          (when (file-exists? lef-path) (delete-file lef-path))
          (when (file-exists? td) (rmdir td)))))))

;; ------------------------------------------------------------------
;; Self-test & CLI
;; ------------------------------------------------------------------

(define (assert-eq label expected actual)
  (unless (equal? expected actual)
    (error (string-append "self-test failed: " label)
           (list 'expected expected 'actual actual))))

(define (self-test)
  (let ((vec (string->utf8 "123456789")))
    (assert-eq "crc16-ccitt" #x29B1 (crc16-ccitt vec))
    (assert-eq "crc32-ieee" #xCBF43926 (crc32-ieee vec)))
  (let* ((dec (make-decoder))
         (pkt (encode-frame FT-XFER-BEGIN 7 (string->utf8 "abc")))
         (stream (bv-append (string->utf8 "hi") pkt)))
    (call-with-values (lambda () (decoder-feed! dec stream))
      (lambda (frames plain)
        (assert-eq "plain-prefix" (string->utf8 "hi") plain)
        (assert-eq "decoded-frames"
                   (list (list FT-XFER-BEGIN 7 (string->utf8 "abc")))
                   frames))))
  ;; Split frame across two feeds
  (let* ((dec (make-decoder))
         (pkt (encode-frame FT-ACK 9 #vu8(9 0)))
         (part1 (bv-slice pkt 0 4))
         (part2 (bv-slice pkt 4 (bytevector-length pkt))))
    (call-with-values (lambda () (decoder-feed! dec part1))
      (lambda (f1 _p1)
        (assert-eq "split-part1" '() f1)))
    (call-with-values (lambda () (decoder-feed! dec part2))
      (lambda (f2 _p2)
        (assert-eq "split-part2" (list (list FT-ACK 9 #vu8(9 0))) f2))))
  ;; Corrupted CRC dropped
  (let* ((dec (make-decoder))
         (pkt (encode-frame FT-ACK 1 #vu8(1 0)))
         (last (- (bytevector-length pkt) 1)))
    (bytevector-u8-set! pkt last (logxor (bytevector-u8-ref pkt last) #xFF))
    (call-with-values (lambda () (decoder-feed! dec pkt))
      (lambda (frames _plain)
        (assert-eq "bad-crc-dropped" '() frames))))
  (display "[alonzo-cli.scm] self-test ok\n"))

(define (usage)
  (display
   (string-append
    "Usage: alonzo-cli.scm [-p PORT] [--laco LACO] <command> [args...]\n"
    "\n"
    "Options:\n"
    "  -p, --port PORT        Serial device (default: /dev/ttyACM0)\n"
    "  --laco LACO            Path to laco compiler (default: laco)\n"
    "  --self-test            Run codec self-tests without hardware\n"
    "  -h, --help             Show this help\n"
    "\n"
    "Commands:\n"
    "  cmd <sexp>             Send a Lisp Listener command (e.g. '(info)')\n"
    "  upload <file.lef> [--name NAME]\n"
    "                         Upload .lef persistently to /SD:\n"
    "  run-ram <file.lef>     Execute .lef directly in RAM\n"
    "  eval <scheme-expr>     Compile with laco and execute in RAM\n"
    "  upload-fw <bin>        Stage /SD:/firmware.bin for Maker Bootloader\n"
    "  upload-ble <ble.bin> <FR8010H.FLM>\n"
    "                         Stage BLE image + FLM for Maker Bootloader\n")))

(define (parse-args args)
  (let loop ((xs args) (port "/dev/ttyACM0") (laco "laco") (pos '()))
    (match xs
      (() (values port laco (reverse pos)))
      ((or ("-h" . _) ("--help" . _)) (usage) (exit 0))
      (("--self-test" . _) (self-test) (exit 0))
      (("-p" p . rest) (loop rest p laco pos))
      (("--port" p . rest) (loop rest p laco pos))
      (("--laco" l . rest) (loop rest port l pos))
      ((a . rest) (loop rest port laco (cons a pos))))))

(define (main argv)
  (call-with-values (lambda () (parse-args (cdr argv)))
    (lambda (port-path laco-bin cmd-args)
      (when (null? cmd-args)
        (usage)
        (exit 2))
      (let ((s (open-serial port-path)))
        (dynamic-wind
          (lambda () #f)
          (lambda ()
            (match cmd-args
              (("cmd" expr)
               (serial-send! s FT-CONSOLE-RX
                             (string->utf8 (string-append expr "\n")))
               (drain-console! s 3.0 0.25))
              (("upload" file)
               (let ((data (read-file-bv file))
                     (name (basename file)))
                 (do-transfer! s KIND-LEF-SD data name)
                 (format #t "uploaded ~a bytes -> /SD:/~a~%"
                         (bytevector-length data) name)))
              (("upload" file "--name" name)
               (let ((data (read-file-bv file)))
                 (do-transfer! s KIND-LEF-SD data name)
                 (format #t "uploaded ~a bytes -> /SD:/~a~%"
                         (bytevector-length data) name)))
              (("run-ram" file)
               (let ((data (read-file-bv file)))
                 (do-transfer! s KIND-LEF-RAM data "")
                 (drain-console! s 5.0 0.25)))
              (("eval" expr)
               (let ((data (compile-scheme-expr expr laco-bin)))
                 (do-transfer! s KIND-LEF-RAM data "")
                 (drain-console! s 5.0 0.25)))
              (("upload-fw" file)
               (let ((data (read-file-bv file)))
                 (do-transfer! s KIND-FIRMWARE data "firmware.bin")
                 (format #t "staged ~a bytes -> /SD:/firmware.bin (run '(reset)' to apply)~%"
                         (bytevector-length data))))
              (("upload-ble" ble-file flm-file)
               (let ((flm-data (read-file-bv flm-file))
                     (ble-data (read-file-bv ble-file)))
                 (do-transfer! s KIND-FIRMWARE flm-data "FR8010H.FLM")
                 (format #t "staged ~a bytes -> /SD:/FR8010H.FLM~%"
                         (bytevector-length flm-data))
                 (do-transfer! s KIND-FIRMWARE ble-data "ble.bin")
                 (format #t "staged ~a bytes -> /SD:/ble.bin (run '(reset)' to flash FR8016HA)~%"
                         (bytevector-length ble-data))))
              (_
               (usage)
               (exit 2))))
          (lambda ()
            (close-serial s)))))))
