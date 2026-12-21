// Expander.cpp —— Stage 5a：派生形式（let / letrec / cond / and / or）
//
// Expander 在 Analyzer 之前工作，输入输出都是 Datum（"语法即数据"）：
//     (let ((x 2)) (+ x 1))   ==>   ((lambda (x) (+ x 1)) 2)
// 展开后只剩核心形式 quote / if / begin / define / set! / lambda / 调用，
// Analyzer 因此不需要认识任何派生语法。
//
// 走法：对整棵语法树做一次递归"代码遍历"(code walk)：
//   * quote 里的东西是数据，不展开；
//   * lambda 的参数表是名字，不展开；只展开过程体；
//   * 其它位置都是表达式，逐个展开；派生形式改写后**再展开一次**，直到只剩核心形式。
//
// 形状错误（如 (let ((x 1))) 缺过程体）在这里或在随后的 Analyzer 里报错均可。
#include "Expander.h"
#include "DatumHelpers.h"
#include "Exception.h"

#include <string>
#include <vector>

namespace Expander {
    using namespace Datum_Utility;
    using namespace Datum_Utility::Helper;

    struct Expander::Impl {
        int fresh_counter = 0;

        // 生成一个用户写不出来的临时名字：'#' 不是合法的标识符字符，
        // 所以 tmp#3 绝不会和用户变量 tmp 冲突（cond / or 的单次求值临时变量用它）。
        Datum fresh_symbol(const std::string& base) { return make_symbol(base + "#" + std::to_string(++fresh_counter)); }

        // 关键字识别：Stage 5b 会在这里加上"宏引入的别名 → 原名"的还原
        static std::string keyword_of(const Datum& head) { return is_symbol(head) ? symbol_name(head) : std::string(); }

        [[noreturn]] static void bad_syntax(const std::string& message, const Datum& form)
        {
            throw SchemeException::Expander_Error(message + ": " + to_string(form));
        }

        Datum expand(const Datum& form);

        std::vector<Datum> expand_all(const std::vector<Datum>& items, size_t from)
        {
            std::vector<Datum> result;
            for (size_t i = from; i < items.size(); ++i) result.push_back(expand(items[i]));
            return result;
        }

        // ---------------- let ----------------
        struct LetBindings {
            std::vector<Datum> names;
            std::vector<Datum> inits;
        };

        // ((name init) ...)：每项恰好两个元素，名字是符号；letrec 不允许 (x) 这种缺初值的写法
        LetBindings parse_bindings(const Datum& bindings_datum, const Datum& form) const
        {
            auto bindings = list_to_vector(bindings_datum);
            if (!bindings) bad_syntax("bindings must be a list", form);
            LetBindings result;
            for (const Datum& binding : *bindings) {
                auto parts = list_to_vector(binding);
                if (!parts || parts->size() != 2 || !is_symbol((*parts)[0])) bad_syntax("each binding must look like (name init)", form);
                result.names.push_back((*parts)[0]);
                result.inits.push_back((*parts)[1]);
            }
            return result;  // 重复名字留给 Analyzer 的 lambda 参数检查
        }

        // (let ((n i) ...) body ...)  ==>  ((lambda (n ...) body ...) i ...)
        Datum expand_let(const std::vector<Datum>& items, const Datum& form)
        {
            if (items.size() >= 2 && is_symbol(items[1])) bad_syntax("named let is not supported", form);
            if (items.size() < 3) bad_syntax("let needs bindings and at least one body expression", form);
            const LetBindings bindings = parse_bindings(items[1], form);
            std::vector<Datum> lambda{make_symbol("lambda"), list_from(bindings.names)};
            lambda.insert(lambda.end(), items.begin() + 2, items.end());
            std::vector<Datum> call{list_from(lambda)};
            call.insert(call.end(), bindings.inits.begin(), bindings.inits.end());
            return expand(list_from(call));
        }

        // (letrec ((n i) ...) body ...)
        //   ==>  (let ((n #f) ...) (set! n i) ... body ...)
        // 占位初值是 #f（项目约定），所有 init 都能看到全部名字，因此可以相互递归。
        Datum expand_letrec(const std::vector<Datum>& items, const Datum& form)
        {
            if (items.size() < 3) bad_syntax("letrec needs bindings and at least one body expression", form);
            const LetBindings bindings = parse_bindings(items[1], form);
            std::vector<Datum> placeholders;
            for (const Datum& name : bindings.names) placeholders.push_back(list_from({name, make_boolean(false)}));
            std::vector<Datum> let{make_symbol("let"), list_from(placeholders)};
            for (size_t i = 0; i < bindings.names.size(); ++i)
                let.push_back(list_from({make_symbol("set!"), bindings.names[i], bindings.inits[i]}));
            let.insert(let.end(), items.begin() + 2, items.end());
            return expand(list_from(let));
        }

        // ---------------- cond ----------------
        // 每次只处理第一个分支，剩下的分支包成 (cond clause ...) 交给下一轮展开（见 OurScheme §5.3 表格）
        Datum expand_cond(const std::vector<Datum>& items, const Datum& form)
        {
            if (items.size() == 1) return expand(list_from({make_symbol("if"), make_boolean(false), make_boolean(false)}));  // (cond) => Void

            auto clause = list_to_vector(items[1]);
            if (!clause || clause->empty()) bad_syntax("cond clause must be a non-empty list", form);
            std::vector<Datum> rest_items{make_symbol("cond")};
            rest_items.insert(rest_items.end(), items.begin() + 2, items.end());
            const Datum rest = list_from(rest_items);
            const Datum& test = (*clause)[0];

            if (keyword_of(test) == "else") {
                if (items.size() != 2) bad_syntax("else must be the last cond clause", form);
                if (clause->size() < 2) bad_syntax("else clause needs at least one expression", form);
                std::vector<Datum> begin{make_symbol("begin")};
                begin.insert(begin.end(), clause->begin() + 1, clause->end());
                return expand(list_from(begin));
            }
            if (clause->size() == 1) {  // (test)：为真时返回测试值本身，测试只求值一次
                const Datum tmp = fresh_symbol("tmp");
                return expand(list_from({make_symbol("let"), list_from({list_from({tmp, test})}),
                                         list_from({make_symbol("if"), tmp, tmp, rest})}));
            }
            if (keyword_of((*clause)[1]) == "=>") {  // (test => proc)：把测试值交给 proc
                if (clause->size() != 3) bad_syntax("=> must be followed by exactly one expression", form);
                const Datum tmp = fresh_symbol("tmp");
                return expand(list_from({make_symbol("let"), list_from({list_from({tmp, test})}),
                                         list_from({make_symbol("if"), tmp, list_from({(*clause)[2], tmp}), rest})}));
            }
            std::vector<Datum> begin{make_symbol("begin")};
            begin.insert(begin.end(), clause->begin() + 1, clause->end());
            return expand(list_from({make_symbol("if"), test, list_from(begin), rest}));
        }

        // ---------------- and / or ----------------
        // (and) => #t，(and e) => e，(and e1 e2 ...) => (if e1 (and e2 ...) #f)
        Datum expand_and(const std::vector<Datum>& items)
        {
            if (items.size() == 1) return make_boolean(true);
            if (items.size() == 2) return expand(items[1]);
            std::vector<Datum> rest{make_symbol("and")};
            rest.insert(rest.end(), items.begin() + 2, items.end());
            return expand(list_from({make_symbol("if"), items[1], list_from(rest), make_boolean(false)}));
        }

        // (or) => #f，(or e) => e，(or e1 e2 ...) => (let ((t e1)) (if t t (or e2 ...)))
        // 用临时变量保证 e1 只求值一次，并返回"决定结果的原始值"（(or #f 0 3) => 0）
        Datum expand_or(const std::vector<Datum>& items)
        {
            if (items.size() == 1) return make_boolean(false);
            if (items.size() == 2) return expand(items[1]);
            std::vector<Datum> rest{make_symbol("or")};
            rest.insert(rest.end(), items.begin() + 2, items.end());
            const Datum tmp = fresh_symbol("or-tmp");
            return expand(list_from({make_symbol("let"), list_from({list_from({tmp, items[1]})}),
                                     list_from({make_symbol("if"), tmp, tmp, list_from(rest)})}));
        }

        // ---------------- 核心形式：只展开其中的子表达式 ----------------
        Datum expand_core(const std::string& keyword, const std::vector<Datum>& items, const Datum& form)
        {
            if (keyword == "quote") return form;  // 数据，原样保留
            if (keyword == "lambda") {
                if (items.size() < 2) return form;  // 形状错误交给 Analyzer 报
                std::vector<Datum> result{make_symbol("lambda"), items[1]};  // 参数表不展开
                for (Datum& body : expand_all(items, 2)) result.push_back(std::move(body));
                return list_from(result);
            }
            if (keyword == "define" && items.size() >= 2 && is_pair(items[1])) {
                // (define (f . formals) body ...) => (define f (lambda formals body ...))
                // 先改写，才能用同一套 lambda 逻辑展开过程体
                std::vector<Datum> lambda{make_symbol("lambda"), cdr(items[1])};
                lambda.insert(lambda.end(), items.begin() + 2, items.end());
                return list_from({make_symbol("define"), car(items[1]), expand(list_from(lambda))});
            }
            // if / begin / set! / (define x e)：关键字后的每一项都展开（set! 的变量名本身是符号，展开不变）
            std::vector<Datum> result{make_symbol(keyword)};
            for (Datum& part : expand_all(items, 1)) result.push_back(std::move(part));
            return list_from(result);
        }
    };

    Datum Expander::Impl::expand(const Datum& form)
    {
        if (!is_pair(form)) return form;  // 符号、字面量、() 原样返回
        auto maybe_items = list_to_vector(form);
        if (!maybe_items) return form;  // (f 1 . 2) 之类：交给 Analyzer 报错
        const std::vector<Datum>& items = *maybe_items;

        const std::string keyword = keyword_of(items[0]);
        if (keyword == "quote" || keyword == "lambda" || keyword == "define" || keyword == "if" ||
            keyword == "begin" || keyword == "set!")
            return expand_core(keyword, items, form);
        if (keyword == "let") return expand_let(items, form);
        if (keyword == "letrec") return expand_letrec(items, form);
        if (keyword == "cond") return expand_cond(items, form);
        if (keyword == "and") return expand_and(items);
        if (keyword == "or") return expand_or(items);
        return list_from(expand_all(items, 0));  // 普通调用：运算符和运算对象都展开
    }

    Expander::Expander() : impl_(std::make_unique<Impl>()) {}
    Expander::~Expander() = default;
    Expander::Expander(Expander&&) noexcept = default;
    Expander& Expander::operator=(Expander&&) noexcept = default;

    std::optional<Datum> Expander::expand_top_level(const Datum& datum)
    {
        return impl_->expand(datum);  // Stage 5a 还没有宏，所以总是产生一个表达式
    }

    void Expander::register_aliases(Frame::CompileEnv&) const
    {
        // Stage 5a 不会引入别名；Stage 5b 实现
    }
}
