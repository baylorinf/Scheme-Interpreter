; Bonus A 验收：1,000,000 次尾调用，不得栈溢出
; 1) 自递归，尾位置在 if / begin 里
(define (loop n) (if (= n 0) 'done (begin (set! n (- n 1)) (loop n))))
(loop 1000000)
; 2) 相互递归（顶层不能前向引用，所以用 letrec）
(letrec ((ev? (lambda (n) (if (= n 0) #t (od? (- n 1)))))
         (od? (lambda (n) (if (= n 0) #f (ev? (- n 1))))))
  (ev? 1000000))
; 3) 带副作用：cond 展开后的尾位置
(define counter 0)
(define (count-up n) (cond ((= n 0) counter) (else (set! counter (+ counter 1)) (count-up (- n 1)))))
(count-up 1000000)
