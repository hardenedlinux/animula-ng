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
;; Sieve of Eratosthenes up to 1000, repeated 10 times -> 168 primes
(define (mark! v i step limit)
  (if (> i limit)
      0
      (begin
        (vector-set! v i #f)
        (mark! v (+ i step) step limit))))

(define (sieve-step v i limit count)
  (if (> i limit)
      count
      (if (vector-ref v i)
          (begin
            (mark! v (+ i i) i limit)
            (sieve-step v (+ i 1) limit (+ count 1)))
          (sieve-step v (+ i 1) limit count))))

(define (sieve limit)
  (let ((v (make-vector (+ limit 1) #t)))
    (sieve-step v 2 limit 0)))

(define (repeat k last)
  (if (= k 0)
      last
      (repeat (- k 1) (sieve 1000))))

(display (repeat 10 0))
(display "\n")
