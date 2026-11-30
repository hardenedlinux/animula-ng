(define l (list 1 2 3))
(define m (append l (list 4 5)))
(+ (+ (list-ref m 3) (car (cdr m))) (if (equal? m '(1 2 3 4 5)) 100 0))
