#include "Frame.h"
#include "Exception.h"
#include "GarbageCollector.h"

#include <algorithm>
#include <stdexcept>

namespace Frame {
    namespace {
        int depth_to_root(const CompileEnv* environment)
        {
            int depth = 0;
            while (environment->parent) {
                environment = environment->parent;
                ++depth;
            }
            return depth;
        }
    }

    CompileEnv::CompileEnv() : parent(nullptr) {}

    CompileEnv::CompileEnv(CompileEnv* parent, const std::vector<std::string>& local)
        : parent(parent), local_vars(local) {}

    std::pair<int, int> CompileEnv::resolve(const std::string& name) const
    {
        int depth = 0;
        const CompileEnv* environment = this;
        while (environment) {
            const auto found = std::find(environment->local_vars.begin(),
                                         environment->local_vars.end(), name);
            if (found != environment->local_vars.end())
                return {depth, static_cast<int>(found - environment->local_vars.begin())};
            environment = environment->parent;
            ++depth;
        }

        const int root_depth = depth_to_root(this);
        const CompileEnv* root = this;
        while (root->parent) root = root->parent;
        const auto alias = root->introduced_aliases.find(name);
        if (alias != root->introduced_aliases.end()) {
            const auto found = std::find(root->local_vars.begin(), root->local_vars.end(),
                                         alias->second);
            if (found != root->local_vars.end())
                return {root_depth, static_cast<int>(found - root->local_vars.begin())};
        }
        return {-1, -1};
    }

    std::pair<int, int> CompileEnv::add(const std::string& name)
    {
        const int index = static_cast<int>(local_vars.size());
        local_vars.push_back(name);
        return {0, index};
    }

    void CompileEnv::remove_last()
    {
        if (local_vars.empty())
            throw std::logic_error("Cannot remove an empty compile-time frame");
        local_vars.pop_back();
    }

    bool CompileEnv::is_global() const
    {
        return parent == nullptr;
    }

    void CompileEnv::add_alias(const std::string& introduced, const std::string& original)
    {
        CompileEnv* root = this;
        while (root->parent) root = root->parent;
        root->introduced_aliases.insert_or_assign(introduced, original);
    }

    // ---------------- 运行时环境 Env（Stage 3） ----------------
    namespace {
        bool assigned(const Datum_Utility::Datum& value) { return value.base != nullptr; }
        Datum_Utility::Datum unassigned() { return Datum_Utility::Datum(static_cast<Datum_Utility::DatumBase*>(nullptr)); }
    }

    Env::Env(std::shared_ptr<Env> parent) : parent(std::move(parent)) { GarbageCollector::track(*this); }

    Env::~Env() { GarbageCollector::untrack(*this); }

    const Env& Env::frame_at(int depth) const
    {
        const Env* frame = this;
        for (int i = 0; i < depth; ++i) {
            if (!frame->parent) throw SchemeException::Fatal_Error("lexical address depth out of range");
            frame = frame->parent.get();
        }
        return *frame;
    }

    Datum_Utility::Datum Env::get(int depth, int index) const
    {
        const Env& frame = frame_at(depth);
        if (index < 0 || static_cast<size_t>(index) >= frame.slots.size() || !assigned(frame.slots[index]))
            throw SchemeException::Evaluator_Error("variable used before it has a value");
        return frame.slots[index];
    }

    void Env::set(int depth, int index, Datum_Utility::Datum value)
    {
        // frame_at 返回 const 引用；这里的帧确实属于本环境链，可以安全修改
        Env& frame = const_cast<Env&>(frame_at(depth));
        if (index < 0 || static_cast<size_t>(index) >= frame.slots.size() || !assigned(frame.slots[index]))
            throw SchemeException::Evaluator_Error("set! of a variable that has no value yet");
        frame.slots[index] = std::move(value);
    }

    void Env::add(Datum_Utility::Datum value) { slots.push_back(std::move(value)); }

    void Env::define(int index, Datum_Utility::Datum value)
    {
        if (index < 0) throw SchemeException::Fatal_Error("negative slot index");
        // 分析期登记过但运行失败的 define 会留下空洞，用"未赋值"占位补齐
        if (static_cast<size_t>(index) >= slots.size()) slots.resize(static_cast<size_t>(index) + 1, unassigned());
        slots[index] = std::move(value);
    }
}
