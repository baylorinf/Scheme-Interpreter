// GarbageCollector.h —— Bonus B：回收 shared_ptr 处理不了的“闭包 <-> 环境”循环
//
// 平时仍由 shared_ptr 的引用计数立即释放对象；这里只负责引用计数永远归不了零的循环。
// 算法是“试删除”（CPython 的循环回收用的也是这个思路），见 GarbageCollector.cpp。
#ifndef SCHEME_PRO_GARBAGE_COLLECTOR_H
#define SCHEME_PRO_GARBAGE_COLLECTOR_H

#include <cstddef>

namespace Frame { struct Env; }

namespace GarbageCollector {
    // 由 Env 的构造 / 析构函数调用，维护“当前存活的所有帧”
    void track(Frame::Env&);
    void untrack(Frame::Env&) noexcept;

    // 记录新分配了 count 个对象；到达阈值就回收一次。
    // 只能在每个正在使用的对象都由某个 shared_ptr 持有时调用。
    void allocated(std::size_t count);

    // 立即回收一次，返回回收的帧数
    std::size_t collect();
}

#endif
