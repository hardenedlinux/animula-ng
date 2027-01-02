;; Compute 50! repeated 20 times (exercises bignum promotion & multiply)
(define (fact n acc)
  (if (= n 0)
      acc
      (fact (- n 1) (* acc n))))

(define (repeat k last)
  (if (= k 0)
      last
      (repeat (- k 1) (fact 50 1))))

(display (repeat 20 0))
(display "\n")
