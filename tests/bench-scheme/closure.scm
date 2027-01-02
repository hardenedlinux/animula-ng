;; Closure allocation and free-variable call benchmark (10,000 calls)
(define (make-adder k)
  (lambda (x) (+ x k)))

(define (run n f acc)
  (if (= n 0)
      acc
      (run (- n 1) f (f acc))))

(display (run 10000 (make-adder 1) 0))
(display "\n")
