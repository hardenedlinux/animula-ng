;; Sieve of Eratosthenes up to 1000, repeated 10 times -> 168 primes
(define (mark! v i step limit)
  (if (> i limit)
      0
      (begin
        (vector-set! v i #f)
        (mark! v (+ i step) step limit))))

(define (sieve-step v i limit count)
  (if (> i limit)
      count
      (if (vector-ref v i)
          (begin
            (mark! v (+ i i) i limit)
            (sieve-step v (+ i 1) limit (+ count 1)))
          (sieve-step v (+ i 1) limit count))))

(define (sieve limit)
  (let ((v (make-vector (+ limit 1) #t)))
    (sieve-step v 2 limit 0)))

(define (repeat k last)
  (if (= k 0)
      last
      (repeat (- k 1) (sieve 1000))))

(display (repeat 10 0))
(display "\n")
