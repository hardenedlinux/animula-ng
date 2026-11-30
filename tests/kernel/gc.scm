(let lp ((i 0) (acc 0))
  (if (= i 20000)
      acc
      (lp (+ i 1) (+ acc (car (cdr (list i 1 2)))))))
