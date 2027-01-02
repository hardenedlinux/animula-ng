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
;; Build a 500-element list, reverse it, and sum it, repeated 20 times
(define (build n acc)
  (if (= n 0)
      acc
      (build (- n 1) (cons n acc))))

(define (rev xs acc)
  (if (null? xs)
      acc
      (rev (cdr xs) (cons (car xs) acc))))

(define (sum xs acc)
  (if (null? xs)
      acc
      (sum (cdr xs) (+ acc (car xs)))))

(define (repeat k acc)
  (if (= k 0)
      acc
      (repeat (- k 1) (+ acc (sum (rev (build 500 '()) '()) 0)))))

(display (repeat 20 0))
(display "\n")
