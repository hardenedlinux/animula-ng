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
