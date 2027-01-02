;; Build a 500-element list, reverse it, and sum it, repeated 20 times
(define (build n acc)
  (if (= n 0)
      acc
      (build (- n 1) (cons n acc))))

(define (rev xs acc)
  (if (null? xs)
      acc
      (rev (cdr xs) (cons (car xs) acc))))

(define (sum xs acc)
  (if (null? xs)
      acc
      (sum (cdr xs) (+ acc (car xs)))))

(define (repeat k acc)
  (if (= k 0)
      acc
      (repeat (- k 1) (+ acc (sum (rev (build 500 '()) '()) 0)))))

(display (repeat 20 0))
(display "\n")
