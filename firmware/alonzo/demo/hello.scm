(define (fib n)
  (if (< n 2)
      n
      (+ (fib (- n 1)) (fib (- n 2)))))

(display "Hello from animula-ng on Alonzo!\n")
(display "fib(10) = ")
(display (fib 10))
(newline)
(fib 10)
