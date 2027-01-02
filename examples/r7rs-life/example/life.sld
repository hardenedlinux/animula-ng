;; SPDX-License-Identifier: GPL-2.0-or-later
;; Copyright (C) 2027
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
(define-library (example life)
  (export life)
  (import (except (scheme base) set!)
          (scheme write)
          (only (laco core) usleep)
          (example grid))
  (begin
    (define (write-nat sp n)
      (when (>= n 10)
        (write-nat sp (quotient n 10)))
      (write-char (integer->char (+ 48 (remainder n 10))) sp))
    (define (write-border sp n)
      (write-char #\+ sp)
      (do ((k 0 (+ k 1)))
          ((= k n))
        (write-char #\- sp))
      (write-string "+\n" sp))
    (define (life-count grid i j)
      (define (count i j)
        (if (ref grid i j) 1 0))
      (+ (count (- i 1) (- j 1))
         (count (- i 1) j)
         (count (- i 1) (+ j 1))
         (count i (- j 1))
         (count i (+ j 1))
         (count (+ i 1) (- j 1))
         (count (+ i 1) j)
         (count (+ i 1) (+ j 1))))
    (define (life-alive? grid i j)
      (case (life-count grid i j)
        ((3) #t)
        ((2) (ref grid i j))
        (else #f)))
    (define (life-print grid gen total)
      (let ((sp (open-output-string))
            (h (rows grid))
            (w (cols grid)))
        (when (> gen 1)
          (write-char (integer->char 27) sp)
          (write-char #\[ sp)
          (write-nat sp (+ h 3))
          (write-string "A\r" sp))
        (write-string "R7RS-small 5.6.2 Game of Life | gen " sp)
        (write-nat sp gen)
        (write-char #\/ sp)
        (write-nat sp total)
        (write-char #\newline sp)
        (write-border sp w)
        (each grid
              (lambda (i j v)
                (when (= j 0) (write-char #\| sp))
                (write-char (if v #\# #\space) sp)
                (when (= j (- w 1))
                  (write-string "|\n" sp))))
        (write-border sp w)
        (display (get-output-string sp))
        (close-output-port sp)))
    (define (life grid iterations)
      (do ((i 0 (+ i 1))
           (grid0 grid grid1)
           (grid1 (make (rows grid) (cols grid)) grid0))
          ((= i iterations))
        (each grid0
              (lambda (j k v)
                (let ((a (life-alive? grid0 j k)))
                  (set! grid1 j k a))))
        (life-print grid1 (+ i 1) iterations)
        (usleep 100000)))))
