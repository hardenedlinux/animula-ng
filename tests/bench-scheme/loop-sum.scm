;; Tail-recursive fixnum sum: 1 + 2 + ... + 50000 = 1250025000 (fits int32)
(define (loop-sum n acc)
  (if (= n 0)
      acc
      (loop-sum (- n 1) (+ acc n))))

(display (loop-sum 50000 0))
(display "\n")
