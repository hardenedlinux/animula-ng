(define (fact n acc)
  (if (= n 0)
      acc
      (fact (- n 1) (* acc n))))

(define b1 (+ 2147483647 10))
(display b1) (newline)
(display (- b1 10)) (newline)
(display (eqv? (- b1 10) 2147483647)) (newline)

(define b2 (- -2147483648 10))
(display b2) (newline)
(display (+ b2 10)) (newline)

(define p100 (expt 2 100))
(display p100) (newline)
(display (fact 50 1)) (newline)

(display (truncate-quotient p100 1000000)) (newline)
(display (remainder p100 1000000)) (newline)
(display (modulo (- 0 p100) 7)) (newline)
(display (remainder (- 0 p100) 7)) (newline)

(display (< 2147483647 b1)) (newline)
(display (> b1 2147483647)) (newline)
(display (< b2 -2147483648)) (newline)
(display (= b1 (+ 2147483647 10))) (newline)
(display (eqv? b1 (+ 2147483647 10))) (newline)
(display (equal? b1 (+ 2147483647 10))) (newline)

(display (integer? p100)) (newline)
(display (exact? p100)) (newline)
(display (odd? p100)) (newline)
(display (even? p100)) (newline)
(display (positive? p100)) (newline)
(display (negative? b2)) (newline)
(display (zero? p100)) (newline)
(display (odd? b1)) (newline)
(display (even? b1)) (newline)
