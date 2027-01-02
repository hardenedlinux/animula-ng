(define (churn n)
  (if (= n 0)
      0
      (begin
        (cons 7 (cons 7 (cons 7 7)))
        (churn (- n 1)))))

(actor-spawn (lambda () (churn 8000)))
(make-bytevector 4 42)
