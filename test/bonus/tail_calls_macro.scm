; 4) 宏 + and / or / let 展开后的尾位置
(define-syntax my-unless (syntax-rules () ((_ c body ...) (if c #f (begin body ...)))))
(define (down n) (and #t (or #f (let ((m (- n 1))) (my-unless (< m 0) (down m))))))
(down 1000000)
