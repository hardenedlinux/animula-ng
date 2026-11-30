(define (f x) (if (< x 0) (raise 'negative) x))
(f -1)
