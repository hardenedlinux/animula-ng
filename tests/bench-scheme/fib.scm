;; Naive recursive Fibonacci (calls fib 22 = 17711)
(define (fib n)
  (if (< n 2)
      n
      (+ (fib (- n 1)) (fib (- n 2)))))

(display (fib 22))
(display "\n")
