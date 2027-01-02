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
(import (scheme base)
        (only (example life) life)
        (rename (prefix (example grid) grid-)
                (grid-make make-grid)))

;; Initialize a 16x24 grid with a glider and a blinker oscillator.
(define grid (make-grid 16 24))

;; Glider
(grid-set! grid 1 2 #t)
(grid-set! grid 2 3 #t)
(grid-set! grid 3 1 #t)
(grid-set! grid 3 2 #t)
(grid-set! grid 3 3 #t)

;; Blinker
(grid-set! grid 10 17 #t)
(grid-set! grid 10 18 #t)
(grid-set! grid 10 19 #t)

;; Run for 50 generations.
(life grid 50)
