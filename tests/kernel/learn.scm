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
(import (laco core) (boom learn))
(define-learn rate (ewma 4))
(define-learn seen (cms 8 4))
(define-learn lat  (hist (10 20 50 100 200)))
(define-learn head (lin 4 655 64 -1000 1000))
(define (feed i)
  (if (= i 200)
      #t
      (begin
        (learn-ewma-update! rate (modulo i 7))
        (learn-cms-add! seen (if (= 0 (modulo i 3)) "execve" "openat") 1)
        (learn-hist-add! lat (* 3 (modulo i 50)))
        (learn-lin-update! head #u8(1 2 3 4) 100)
        (feed (+ i 1)))))
(feed 0)
(learn-snapshot!)
(+ (+ (learn-cms-query seen "execve") (learn-hist-quantile lat 32768))
   (learn-ewma-mean rate))
