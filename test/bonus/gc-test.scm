; Bonus B 验收输入：反复创建并丢弃“闭包 <-> 环境”循环，同时保留一个有状态的闭包
(define make-counter (lambda (n) (lambda () (set! n (+ n 1)) n)))
(define keep (make-counter 0))
; 每次调用都造一个循环：帧的槽位 self 指向闭包，闭包又捕获这个帧
(define make-cycle
  (lambda (self payload) (set! self (lambda () (cons self payload))) #t))
; letrec 相互递归：两个闭包和同一个帧互相指
(define make-letrec
  (lambda (n)
    (letrec ((even? (lambda (k) (if (= k 0) #t (odd? (- k 1)))))
             (odd? (lambda (k) (if (= k 0) #f (even? (- k 1))))))
      (even? n))))
(define churn
  (lambda (n)
    (if (= n 0) 'done
        (begin (make-cycle #f (list n n n)) (make-letrec 2) (churn (- n 1))))))
(keep)          ; 1
(churn 2000)    ; done
(keep)          ; 2
(churn 20000)   ; done，累计 22000 次
(keep)          ; 3
