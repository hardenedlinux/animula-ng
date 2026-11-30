(let lp ((i 0) (acc 0))
  (if (= i 10000) acc (lp (+ i 1) (+ acc i))))
