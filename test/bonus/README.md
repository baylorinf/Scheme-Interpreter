# Bonus 验收材料

完成的选项：**A 尾递归**、**B 垃圾回收**、**D Git 历史**。以下命令都在仓库根目录、Linux / WSL 下运行。

## A 尾递归

实现：`src/Evaluator.cpp` 的 `TailCall` 蹦床（`unwrap`）。

```sh
./build/SCHEME_INT < test/bonus/tail_calls.scm         # 自递归、相互递归、副作用，各 1,000,000 次
./build/SCHEME_INT < test/bonus/tail_calls_macro.scm   # 宏 + and / or / let 展开后的尾位置
test/bonus/tail_calls_stack.sh ./build/SCHEME_INT      # 比较 100,000 与 1,000,000 次的栈空间
```

实测自递归、相互递归、宏展开三种情况，两种次数的栈都是 132 kB。

## B 垃圾回收

实现：`include/GarbageCollector.h`、`src/GarbageCollector.cpp`，算法说明见源文件开头。

```sh
valgrind --leak-check=full --show-leak-kinds=all ./build/SCHEME_INT < test/bonus/gc-test.scm
test/bonus/gc-valgrind.sh ./build/SCHEME_INT gc-report   # 同一进程内采集两次快照
```

输入 `gc-test.scm` 反复创建并丢弃闭包与环境的循环，同时保留有状态的闭包 `keep`，它在分配前后依次返回 1、2、3。
一次运行的结果保存在 `gc-report/`：

| | 2,000 次循环后 | 22,000 次循环后 | 退出后 |
|---|---|---|---|
| definitely / indirectly lost | 0 | 0 | 0 |
| 各类别总字节数 | 560112 | 559048 | 0 |

运行中的 `possibly lost` 不是泄漏：`make_shared` 把对象和引用计数放在同一块内存里，指针指向块的中间，Valgrind 会把只有这种指针的块归为 possibly lost。

## D Git 历史

- 每个提交只做一件事，单独检出都能编译，并通过对应阶段的测试，可以直接 `git bisect`。
- 每个阶段有附注标签：`git tag -n`；对比两个阶段：`git diff stage-3-evaluator bonus-a-tail-calls -- src/Evaluator.cpp`。
- Bonus B 在独立分支上完成，用 `--no-ff` 合并：`git log --graph --oneline`。
