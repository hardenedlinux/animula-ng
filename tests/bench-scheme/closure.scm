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
;; Closure allocation and free-variable call benchmark (10,000 calls)
(define (make-adder k)
  (lambda (x) (+ x k)))

(define (run n f acc)
  (if (= n 0)
      acc
      (run (- n 1) f (f acc))))

(display (run 10000 (make-adder 1) 0))
(display "\n")
