(define (adder x) (lambda (y) (+ x y)))
(define add3 (adder 3))
(add3 4)
