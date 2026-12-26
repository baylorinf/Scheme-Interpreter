// GarbageCollector.cpp —— Bonus B：循环垃圾回收
//
// 为什么只需要登记 Env：
//   Pair 和闭包造好后就不能再改（没有 set-car!），所以它们只能指向比自己更早的对象。
//   要形成循环，必须有一次“往旧对象里写新值”，而能被改写的只有 Env 的槽位（define / set!）。
//   因此每个循环都至少经过一个 Env；清空垃圾 Env，循环就断了。
//
// 怎么判断一个对象是垃圾（不需要知道 C++ 栈上有哪些根）：
//   1. 从所有 Env 出发，找到能到达的 Pair / 闭包 / Env，数出每个对象被“堆内部”指了几次；
//   2. use_count() > 内部次数，说明还有外面的 shared_ptr（C++ 局部变量、main 里的全局环境）拿着它，
//      它就是根；
//   3. 从根出发标记，能到达的都存活；
//   4. 剩下的 Env 只被彼此引用，是垃圾：清空它们的槽位和 parent，引用计数会完成实际的释放。
#include "GarbageCollector.h"

#include "Analyzer.h"  // ClosureProcedure 里有 vector<ASTNode>，需要完整类型
#include "Evaluator.h"
#include "Frame.h"

#include <algorithm>
#include <unordered_map>
#include <utility>
#include <vector>

namespace GarbageCollector {
    namespace {
        using Datum_Utility::Datum;
        using Datum_Utility::Datum_Type;
        using Datum_Utility::DatumBase;
        using Datum_Utility::PairDatum;
        using Frame::Env;

        constexpr std::size_t minimum_threshold = 10000;

        struct Heap {
            std::vector<Env*> frames;
            std::size_t allocations = 0;
            std::size_t threshold = minimum_threshold;
            bool collecting = false;

            // 程序退出时 main 的局部变量已经析构，剩下的都是循环，在这里做最后一次回收
            ~Heap() { collect(); }
        };

        Heap& heap()
        {
            static Heap instance;
            return instance;
        }

        // 堆里的一个对象：Env，或者 Pair / 闭包（二选一）
        struct Object {
            Env* frame;
            DatumBase* datum;
            long owners;        // use_count()
            long internal = 0;  // 来自堆内部的引用数
            bool live = false;
        };

        class Graph {
            std::vector<Object> objects;
            std::unordered_map<const void*, std::size_t> index;

            std::size_t add(Env* frame, DatumBase* datum, long owners)
            {
                const void* key = frame ? static_cast<const void*>(frame) : datum;
                const auto [entry, inserted] = index.try_emplace(key, objects.size());
                if (inserted) objects.push_back({frame, datum, owners});
                return entry->second;
            }

            // 对 object 直接指向的每个 Env / Pair / 闭包调用一次 visit(下标)
            template <typename Visit>
            void for_each_child(std::size_t position, Visit visit)
            {
                // 按值取出：visit 可能让 objects 扩容
                Env* const frame = objects[position].frame;
                DatumBase* const datum = objects[position].datum;
                const auto visit_frame = [&](const std::shared_ptr<Env>& child) {
                    if (child) visit(add(child.get(), nullptr, child.use_count()));
                };
                const auto visit_datum = [&](const Datum& child) {
                    if (!child.base) return;  // 还没有值的槽位
                    const Datum_Type type = child.getType();
                    if (type == Datum_Type::D_Pair || type == Datum_Type::D_Closure)
                        visit(add(nullptr, child.base.get(), child.base.use_count()));
                };

                if (frame) {
                    visit_frame(frame->parent);
                    for (const Datum& slot : frame->slots) visit_datum(slot);
                } else if (datum->getType() == Datum_Type::D_Pair) {
                    const auto& [car, cdr] = static_cast<const PairDatum*>(datum)->value;
                    visit_datum(car);
                    visit_datum(cdr);
                } else {
                    visit_frame(static_cast<const Evaluator::ClosureProcedure*>(datum)->environment());
                }
            }

        public:
            explicit Graph(const std::vector<Env*>& frames)
            {
                index.reserve(frames.size() * 2);
                for (Env* frame : frames) add(frame, nullptr, frame->weak_from_this().use_count());
                // objects 会边遍历边变长，所以用下标；全程没有递归，长列表也不会爆栈
                for (std::size_t i = 0; i < objects.size(); ++i)
                    for_each_child(i, [this](std::size_t child) { ++objects[child].internal; });
            }

            // 标记存活对象，返回存活数量
            std::size_t mark()
            {
                std::vector<std::size_t> pending;
                const auto reach = [&](std::size_t position) {
                    if (objects[position].live) return;
                    objects[position].live = true;
                    pending.push_back(position);
                };
                for (std::size_t i = 0; i < objects.size(); ++i)
                    if (objects[i].owners > objects[i].internal) reach(i);
                std::size_t live = 0;
                while (!pending.empty()) {
                    const std::size_t position = pending.back();
                    pending.pop_back();
                    ++live;
                    for_each_child(position, reach);
                }
                return live;
            }

            std::vector<std::shared_ptr<Env>> garbage_frames() const
            {
                std::vector<std::shared_ptr<Env>> garbage;
                for (const Object& object : objects)
                    // use_count 为 0 的帧正在构造或析构，不归我们管
                    if (object.frame && !object.live && object.owners > 0)
                        garbage.push_back(object.frame->shared_from_this());
                return garbage;
            }
        };
    }

    void track(Env& frame)
    {
        auto& frames = heap().frames;
        frame.gc_index = frames.size();
        frames.push_back(&frame);
    }

    void untrack(Env& frame) noexcept
    {
        // 用最后一个帧填补空位，O(1) 删除
        auto& frames = heap().frames;
        frames[frame.gc_index] = frames.back();
        frames[frame.gc_index]->gc_index = frame.gc_index;
        frames.pop_back();
    }

    void allocated(std::size_t count)
    {
        Heap& state = heap();
        state.allocations += count;
        if (state.allocations >= state.threshold) collect();
    }

    std::size_t collect()
    {
        Heap& state = heap();
        if (state.collecting) return 0;
        state.collecting = true;

        std::vector<std::shared_ptr<Env>> garbage;
        std::size_t live = 0;
        {
            Graph graph(state.frames);
            live = graph.mark();
            garbage = graph.garbage_frames();
        }

        // garbage 拿着所有垃圾帧，所以清空时不会有帧沿 parent 链递归析构
        for (const auto& frame : garbage) {
            frame->slots.clear();
            frame->parent.reset();
        }
        const std::size_t count = garbage.size();
        garbage.clear();

        // 存活对象越多，下次回收越晚：扫描的总代价与分配的总量成正比
        state.allocations = 0;
        state.threshold = std::max(minimum_threshold, live);
        state.collecting = false;
        return count;
    }
}
