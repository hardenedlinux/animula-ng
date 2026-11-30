(define b (make-bytevector 4 7))
(bytevector-u8-set! b 1 9)
(+ (bytevector-u8-ref b 0) (bytevector-u8-ref b 1) (bytevector-length b))
