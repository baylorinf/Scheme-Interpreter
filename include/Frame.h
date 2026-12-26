#ifndef SCHEME_PRO_FRAME_H
#define SCHEME_PRO_FRAME_H

#include "Datum.h"

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Frame {
    struct CompileEnv {
        CompileEnv* parent;
        std::vector<std::string> local_vars;
        std::unordered_map<std::string, std::string> introduced_aliases;

        CompileEnv();
        CompileEnv(CompileEnv*, const std::vector<std::string>&);
        std::pair<int, int> resolve(const std::string&) const;
        std::pair<int, int> add(const std::string&);
        void remove_last();
        bool is_global() const;
        void add_alias(const std::string&, const std::string&);
    };

    // 运行时环境（Stage 3 实现）
    //   一帧 = 一组按槽位编号的值 + 指向外层帧的指针。
    //   槽位顺序与 CompileEnv::local_vars 完全一致，所以 Analyzer 给出的 (depth, index)
    //   可以直接用来取值：先沿 parent 走 depth 步，再取第 index 个槽位。
    //   用 shared_ptr 串起来：闭包捕获帧后，过程返回了帧也不会被释放。
    struct Env : std::enable_shared_from_this<Env> {
        std::shared_ptr<Env> parent;
        // 槽位里 base 为空的 Datum 表示"名字已在分析期登记，但还没有值"
        //（例如 define 的初值在运行时出错）。读取这种槽位会报错。
        std::vector<Datum_Utility::Datum> slots;
        std::size_t gc_index = 0;  // 在垃圾回收器登记表里的下标（Bonus B）

        explicit Env(std::shared_ptr<Env> = {});
        ~Env();
        Env(const Env&) = delete;             // 登记表里存的是地址，帧不能复制
        Env& operator=(const Env&) = delete;
        Datum_Utility::Datum get(int depth, int index) const;
        void set(int depth, int index, Datum_Utility::Datum);   // set!：槽位必须已有值
        void add(Datum_Utility::Datum);                          // 追加一个槽位（绑定参数）
        void define(int index, Datum_Utility::Datum);            // 顶层 define：按编号写入，必要时扩容

    private:
        const Env& frame_at(int depth) const;
    };
}

#endif
