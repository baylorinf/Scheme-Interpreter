#!/usr/bin/env bash
# Bonus B 验收：在同一进程里，分别于 2,000 和 22,000 次循环后采集 Valgrind 泄漏快照，再检查退出时的泄漏摘要。
# 用法（Linux / WSL，仓库根目录）：test/bonus/gc-valgrind.sh ./build/SCHEME_INT [输出目录]
set -euo pipefail
exe=${1:?usage: gc-valgrind.sh <SCHEME_INT> [output-dir]}
out=${2:-gc-report}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
mkfifo "$work/in"

# stdbuf 让输出逐行刷新，脚本才能知道解释器算到了哪一步
stdbuf -oL valgrind --vgdb=yes --vgdb-error=999999 --leak-check=full --show-leak-kinds=all \
    --log-file="$out/valgrind.log" "$exe" < "$work/in" > "$out/output.txt" &
pid=$!
exec 3> "$work/in"

wait_lines() {
    for _ in $(seq 600); do
        [ "$(wc -l < "$out/output.txt")" -ge "$1" ] && return
        kill -0 $pid 2>/dev/null || { echo "interpreter exited early"; exit 1; }
        sleep 0.1
    done
    echo "timeout"; exit 1
}
snapshot() { vgdb --pid=$pid leak_check summary any > "$out/$1.txt" 2>&1; }

lines=0
while IFS= read -r line || [ -n "$line" ]; do
    printf '%s\n' "$line" >&3
    case $line in
        '(churn 2000)'*)  lines=$((lines + 1)); wait_lines $lines; snapshot snapshot-2000 ;;
        '(churn 20000)'*) lines=$((lines + 1)); wait_lines $lines; snapshot snapshot-22000 ;;
        '(keep)'*)        lines=$((lines + 1)); wait_lines $lines ;;
    esac
done < "$here/gc-test.scm"
exec 3>&-
wait $pid

diff "$out/output.txt" <(tr -d '\r' < "$here/gc-test.ans") && echo "output: OK"
total() { grep -oE '(definitely|indirectly|possibly) lost: [0-9,]+|still reachable: [0-9,]+' "$1" |
    sed 's/.*: //; s/,//g' | awk '{ s += $1 } END { print s + 0 }'; }
a=$(total "$out/snapshot-2000.txt"); b=$(total "$out/snapshot-22000.txt")
echo "2,000 loops: $a bytes; 22,000 loops: $b bytes; growth: $((b - a)) bytes (limit 16777216)"
[ "$a" -gt 0 ] && [ $((b - a)) -le 16777216 ] && echo "growth: OK"
sed -n '/HEAP SUMMARY/,$p' "$out/valgrind.log" | tail -12
if grep -qE '(definitely|indirectly) lost: [1-9]' "$out/valgrind.log"; then echo "leak: FAIL"; exit 1; fi
echo "leak: OK"
