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
(define-learn c (cms 6 2))
(learn-cms-add! c "x" 5)
(learn-snapshot!)
(learn-cms-add! c "x" 100)
(learn-restore!)
(if (equal? (learn-state-hash) (learn-reference-hash))
    (learn-cms-query c "x")
    -1)
