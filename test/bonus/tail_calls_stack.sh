#!/usr/bin/env bash
# Bonus A 验收：比较 100,000 次和 1,000,000 次尾调用的峰值栈空间（自递归、相互递归、宏展开）。
# 用法（Linux / WSL）：test/bonus/tail_calls_stack.sh ./build/SCHEME_INT
set -euo pipefail
exe=${1:?usage: tail_calls_stack.sh <SCHEME_INT>}
programs=(
    "(define (f n) (if (= n 0) 'done (begin 0 (f (- n 1)))))"
    "(define o #f) (define (f n) (if (= n 0) 'done (o (- n 1)))) (set! o (lambda (n) (if (= n 0) 'done (f (- n 1)))))"
    "(define-syntax my-if (syntax-rules () ((_ c a b) (cond (c a) (else b))))) (define (f n) (my-if (= n 0) 'done (f (- n 1))))"
)
names=(self mutual macro)
for i in 0 1 2; do
    for n in 100000 1000000; do
        fifo=$(mktemp -u); mkfifo "$fifo"; result=$(mktemp)
        stdbuf -oL "$exe" < "$fifo" > "$result" & pid=$!
        exec 3> "$fifo"
        printf '%s\n(f %s)\n' "${programs[$i]}" "$n" >&3
        until grep -q done "$result"; do kill -0 $pid; sleep 0.05; done
        # 主线程的栈只增不减，VmStk 就是到目前为止的峰值
        printf '%-7s %8d calls: stack %s\n' "${names[$i]}" "$n" "$(awk '/VmStk/ {print $2, $3}' /proc/$pid/status)"
        exec 3>&-; wait $pid; rm -f "$fifo" "$result"
    done
done
