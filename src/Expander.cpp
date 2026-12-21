// Expander.cpp —— Stage 5b：派生形式 + define-syntax / syntax-rules（含卫生性）
//
// 本文件在 Stage 5a 的基础上增加了（搜索 "Stage 5b" 可以找到所有新增点）：
//   * 宏表 macros：define-syntax 只登记规则，不产生表达式（expand_top_level 返回 nullopt）；
//   * 模式匹配 match：字面量 literal、通配 _、模式变量、嵌套列表、dotted tail、ellipsis；
//   * 模板展开 transcribe：按 ellipsis 深度展开重复变量；
//   * 卫生性：模板里引入的每个标识符都改名为 name#N（用户写不出 '#'），并记录别名
//       name#N -> name。别名有两个用途：
//         1) Expander 自己识别关键字：if#3 仍然被当作 if，my-and#7 仍然是宏 my-and；
//         2) register_aliases 把它交给 CompileEnv：Analyzer 解析 +#5 时，若局部没有它，
//            就按别名找到"定义处"（顶层）的 +。所以 (let ((+ ...)) (add-one 4)) 不会被劫持；
//       而改名后的 tmp#4 被宏自己的 let 绑定，也就不会捕获调用处的同名变量 tmp。
//   * 定义区（definition section）：第一个普通表达式之后再 define-syntax 报错。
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

#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Expander {
    using namespace Datum_Utility;
    using namespace Datum_Utility::Helper;

    // ---------------- Stage 5b：宏的数据结构 ----------------
    namespace {
        struct Rule {
            Datum pattern;   // 整个模式，第一个元素（宏名或 _）在匹配时忽略
            Datum templ;     // 模板
        };
        struct Macro {
            std::unordered_set<std::string> literals;
            std::vector<Rule> rules;  // 按书写顺序尝试，第一条匹配的规则生效
        };

        // 匹配结果树：深度 0 的变量直接存语法片段；位于 ellipsis 之下的变量存一串子结果
        struct MatchTree {
            Datum datum = NilAccessor::nil_datum();
            bool sequence = false;
            std::vector<MatchTree> items;
        };
        using Bindings = std::unordered_map<std::string, MatchTree>;

        bool is_ellipsis(const Datum& datum) { return is_symbol_named(datum, "..."); }

        // 把 (a b . c) 拆成 items = [a, b]，tail = c；proper list 的 tail 是 ()
        std::pair<std::vector<Datum>, Datum> flatten(const Datum& list)
        {
            std::vector<Datum> items;
            Datum current = list;
            while (is_pair(current)) {
                items.push_back(car(current));
                current = cdr(current);
            }
            return {std::move(items), current};
        }

        // 结构相等（用于非字面量原子模式和同名模式变量的一致性约束）
        bool same_syntax(const Datum& a, const Datum& b)
        {
            if (a.getType() != b.getType()) return false;
            switch (a.getType()) {
                case Datum_Type::D_Pair: return same_syntax(car(a), car(b)) && same_syntax(cdr(a), cdr(b));
                case Datum_Type::D_NIL: return true;
                default: return to_string(a) == to_string(b);
            }
        }

        const std::unordered_set<std::string>& reserved_keywords()
        {
            static const std::unordered_set<std::string> names{
                "quote", "if", "begin", "define", "set!", "lambda",
                "let", "letrec", "cond", "and", "or", "else", "=>", "define-syntax", "syntax-rules", "..."};
            return names;
        }
    }

    struct Expander::Impl {
        int fresh_counter = 0;
        // ---- Stage 5b 新增的持久状态 ----
        std::unordered_map<std::string, Macro> macros;
        std::unordered_map<std::string, std::string> aliases;            // name#N -> name
        std::vector<std::pair<std::string, std::string>> pending_aliases;  // 还没交给 CompileEnv 的别名
        bool definitions_open = true;  // 是否仍处在顶层定义区
        int expansion_budget = 0;      // 防止递归宏无限展开

        // 生成一个用户写不出来的临时名字：'#' 不是合法的标识符字符，
        // 所以 tmp#3 绝不会和用户变量 tmp 冲突（cond / or 的单次求值临时变量用它）。
        Datum fresh_symbol(const std::string& base) { return make_symbol(base + "#" + std::to_string(++fresh_counter)); }

        // Stage 5b：沿别名链还原原名，例如 if#3 -> if
        std::string base_name(std::string name) const
        {
            for (auto it = aliases.find(name); it != aliases.end(); it = aliases.find(name)) name = it->second;
            return name;
        }
        // 关键字识别：模板引入的 if#3 / else#4 / my-and#7 都还原成原名再比较
        std::string keyword_of(const Datum& head) const { return is_symbol(head) ? base_name(symbol_name(head)) : std::string(); }

        // quote 里的数据要把宏改过的名字还原：模板 'foo 展开后仍应是 (quote foo)
        Datum strip_syntax(const Datum& datum) const
        {
            if (is_symbol(datum)) return make_symbol(base_name(symbol_name(datum)));
            if (!is_pair(datum)) return datum;
            auto [items, tail] = flatten(datum);
            for (Datum& item : items) item = strip_syntax(item);
            return list_from(items, strip_syntax(tail));
        }

        [[noreturn]] void bad_syntax(const std::string& message, const Datum& form) const
        {
            throw SchemeException::Expander_Error(message + ": " + to_string(strip_syntax(form)));
        }

        // =================== Stage 5b：define-syntax ===================
        // 检查模式：每层列表最多一个 ...，... 不能打头；同名模式变量只允许出现在深度 0
        void validate_pattern(const Datum& pattern, const Macro& macro, int depth,
                              std::unordered_map<std::string, std::vector<int>>& seen, const Datum& form) const
        {
            if (is_symbol(pattern)) {
                const std::string& name = symbol_name(pattern);
                if (name == "...") bad_syntax("misplaced ellipsis in pattern", form);
                if (name != "_" && !macro.literals.count(name)) seen[name].push_back(depth);
                return;
            }
            if (!is_pair(pattern)) return;
            auto [items, tail] = flatten(pattern);
            int ellipses = 0;
            for (size_t i = 0; i < items.size(); ++i) {
                if (is_ellipsis(items[i])) {
                    if (i == 0 || ++ellipses > 1) bad_syntax("at most one ellipsis per list, and not first", form);
                    continue;
                }
                const bool repeated = i + 1 < items.size() && is_ellipsis(items[i + 1]);
                validate_pattern(items[i], macro, depth + (repeated ? 1 : 0), seen, form);
            }
            validate_pattern(tail, macro, depth, seen, form);
        }

        // (define-syntax name (syntax-rules (literal ...) (pattern template) ...))
        void define_macro(const std::vector<Datum>& items, const Datum& form)
        {
            if (items.size() != 3 || !is_symbol(items[1])) bad_syntax("define-syntax needs a name and syntax-rules", form);
            const std::string name = base_name(symbol_name(items[1]));
            if (reserved_keywords().count(name)) bad_syntax("cannot redefine a core keyword as a macro", form);

            auto spec = list_to_vector(items[2]);
            if (!spec || spec->size() < 2 || keyword_of((*spec)[0]) != "syntax-rules")
                bad_syntax("only (syntax-rules (literals ...) rules ...) is supported", form);

            Macro macro;
            auto literals = list_to_vector((*spec)[1]);
            if (!literals) bad_syntax("syntax-rules literals must be a list", form);
            for (const Datum& literal : *literals) {
                if (!is_symbol(literal)) bad_syntax("syntax-rules literal must be a symbol", form);
                macro.literals.insert(symbol_name(literal));
            }
            for (size_t i = 2; i < spec->size(); ++i) {
                auto rule = list_to_vector((*spec)[i]);
                if (!rule || rule->size() != 2 || !is_pair((*rule)[0])) bad_syntax("each rule must be (pattern template)", form);
                std::unordered_map<std::string, std::vector<int>> seen;
                validate_pattern(cdr((*rule)[0]), macro, 0, seen, form);
                for (const auto& [var, depths] : seen)
                    if (depths.size() > 1 && *std::max_element(depths.begin(), depths.end()) > 0)
                        bad_syntax("pattern variable '" + var + "' repeated under an ellipsis", form);
                macro.rules.push_back({(*rule)[0], (*rule)[1]});
            }
            macros.insert_or_assign(name, std::move(macro));  // 允许重新定义同名宏
        }

        // =================== Stage 5b：模式匹配 ===================
        static void collect_pattern_vars(const Datum& pattern, const Macro& macro, std::vector<std::string>& out)
        {
            if (is_symbol(pattern)) {
                const std::string& name = symbol_name(pattern);
                if (name != "_" && name != "..." && !macro.literals.count(name)) out.push_back(name);
            } else if (is_pair(pattern)) {
                collect_pattern_vars(car(pattern), macro, out);
                collect_pattern_vars(cdr(pattern), macro, out);
            }
        }

        bool match(const Datum& pattern, const Datum& form, const Macro& macro, Bindings& bindings) const
        {
            if (is_symbol(pattern)) {
                const std::string& name = symbol_name(pattern);
                if (name == "_") return true;  // 通配：匹配任何东西，但不绑定
                if (macro.literals.count(name))  // 字面量：输入必须是同名符号（按还原后的名字比较）
                    return is_symbol(form) && base_name(symbol_name(form)) == name;
                auto [it, inserted] = bindings.try_emplace(name);
                if (!inserted) return same_syntax(it->second.datum, form);  // 同名变量须匹配相同片段
                it->second.datum = form;
                return true;
            }
            if (is_nil(pattern)) return is_nil(form);
            if (!is_pair(pattern)) return same_syntax(pattern, form);  // 数字、字符串等原子：按值相等

            auto [pattern_items, pattern_tail] = flatten(pattern);
            auto [form_items, form_tail] = flatten(form);

            const auto ellipsis = std::find_if(pattern_items.begin(), pattern_items.end(), is_ellipsis);
            if (ellipsis == pattern_items.end()) {
                // 没有 ...：逐个对齐；剩余部分（可能为空）交给 tail 模式
                if (form_items.size() < pattern_items.size()) return false;
                for (size_t i = 0; i < pattern_items.size(); ++i)
                    if (!match(pattern_items[i], form_items[i], macro, bindings)) return false;
                const Datum rest = list_from(std::vector<Datum>(form_items.begin() + static_cast<long>(pattern_items.size()), form_items.end()), form_tail);
                return match(pattern_tail, rest, macro, bindings);
            }

            // 有 ...：p_0 .. p_{k-1}  repeated ...  q_0 .. q_{m-1}  [. tail]
            const size_t repeated_index = static_cast<size_t>(ellipsis - pattern_items.begin()) - 1;
            const size_t before = repeated_index;
            const size_t after = pattern_items.size() - repeated_index - 2;
            if (form_items.size() < before + after) return false;
            if (is_nil(pattern_tail) && !is_nil(form_tail)) return false;

            for (size_t i = 0; i < before; ++i)
                if (!match(pattern_items[i], form_items[i], macro, bindings)) return false;

            const Datum& repeated = pattern_items[repeated_index];
            std::vector<std::string> vars;
            collect_pattern_vars(repeated, macro, vars);
            for (const std::string& var : vars) bindings[var].sequence = true;  // 零次匹配时也要有空序列

            const size_t count = form_items.size() - before - after;
            for (size_t i = 0; i < count; ++i) {
                Bindings one;
                if (!match(repeated, form_items[before + i], macro, one)) return false;
                for (const std::string& var : vars) bindings[var].items.push_back(std::move(one[var]));
            }
            for (size_t i = 0; i < after; ++i)
                if (!match(pattern_items[repeated_index + 2 + i], form_items[before + count + i], macro, bindings)) return false;
            return match(pattern_tail, form_tail, macro, bindings);
        }

        // =================== Stage 5b：模板展开 ===================
        // renames：本次展开中"模板自带标识符 -> 新名字"的映射，同一次展开内保持一致
        Datum rename(const std::string& name, std::unordered_map<std::string, std::string>& renames)
        {
            auto [it, inserted] = renames.try_emplace(name);
            if (inserted) {
                it->second = name + "#" + std::to_string(++fresh_counter);
                aliases.emplace(it->second, name);
                pending_aliases.emplace_back(it->second, name);
            }
            return make_symbol(it->second);
        }

        static void collect_template_symbols(const Datum& templ, std::vector<std::string>& out)
        {
            if (is_symbol(templ)) out.push_back(symbol_name(templ));
            else if (is_pair(templ)) {
                collect_template_symbols(car(templ), out);
                collect_template_symbols(cdr(templ), out);
            }
        }

        Datum transcribe(const Datum& templ, const Bindings& bindings,
                         std::unordered_map<std::string, std::string>& renames, const Datum& form)
        {
            if (is_symbol(templ)) {
                const std::string& name = symbol_name(templ);
                if (auto it = bindings.find(name); it != bindings.end()) {
                    if (it->second.sequence) bad_syntax("pattern variable '" + name + "' used without enough ellipses", form);
                    return it->second.datum;  // 模式变量：换成用户写的语法片段（不改名）
                }
                if (name == "...") bad_syntax("misplaced ellipsis in template", form);
                return rename(name, renames);  // 模板自带的标识符：改名，实现卫生性
            }
            if (!is_pair(templ)) return templ;

            auto [items, tail] = flatten(templ);
            std::vector<Datum> output;
            for (size_t i = 0; i < items.size(); ++i) {
                const bool repeated = i + 1 < items.size() && is_ellipsis(items[i + 1]);
                if (!repeated) {
                    output.push_back(transcribe(items[i], bindings, renames, form));
                    continue;
                }
                // sub ... ：找出 sub 中"在这一层是序列"的模式变量，它们决定重复次数
                std::vector<std::string> symbols;
                collect_template_symbols(items[i], symbols);
                std::vector<std::string> drivers;
                for (const std::string& symbol : symbols) {
                    auto it = bindings.find(symbol);
                    if (it != bindings.end() && it->second.sequence &&
                        std::find(drivers.begin(), drivers.end(), symbol) == drivers.end())
                        drivers.push_back(symbol);
                }
                if (drivers.empty()) bad_syntax("ellipsis in template follows no repeated pattern variable", form);
                const size_t count = bindings.at(drivers.front()).items.size();
                for (const std::string& driver : drivers)
                    if (bindings.at(driver).items.size() != count) bad_syntax("repeated pattern variables have different lengths", form);

                for (size_t k = 0; k < count; ++k) {
                    Bindings step = bindings;  // 在这一轮里，driver 变量降一层：取第 k 个
                    for (const std::string& driver : drivers) step[driver] = bindings.at(driver).items[k];
                    output.push_back(transcribe(items[i], step, renames, form));
                }
                ++i;  // 跳过 ...
            }
            return list_from(output, transcribe(tail, bindings, renames, form));
        }

        Datum expand_macro(const Macro& macro, const Datum& form)
        {
            if (++expansion_budget > 100000)
                throw SchemeException::Infinite_Loop("macro expansion did not terminate");
            for (const Rule& rule : macro.rules) {
                Bindings bindings;
                if (!match(cdr(rule.pattern), cdr(form), macro, bindings)) continue;  // 跳过宏名位置
                std::unordered_map<std::string, std::string> renames;
                return transcribe(rule.templ, bindings, renames, form);
            }
            bad_syntax("no syntax-rules pattern matches", form);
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
            if (keyword == "quote") {  // 数据：不展开，但要还原宏改过的名字（Stage 5b）
                std::vector<Datum> result{make_symbol("quote")};
                for (size_t i = 1; i < items.size(); ++i) result.push_back(strip_syntax(items[i]));
                return list_from(result);
            }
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
        // Stage 5b：宏调用。展开结果可能仍含宏或派生形式，所以再展开一次
        if (auto macro = macros.find(keyword); macro != macros.end()) return expand(expand_macro(macro->second, form));
        if (keyword == "define-syntax") bad_syntax("define-syntax is only allowed at top level", form);
        return list_from(expand_all(items, 0));  // 普通调用：运算符和运算对象都展开
    }

    Expander::Expander() : impl_(std::make_unique<Impl>()) {}
    Expander::~Expander() = default;
    Expander::Expander(Expander&&) noexcept = default;
    Expander& Expander::operator=(Expander&&) noexcept = default;

    std::optional<Datum> Expander::expand_top_level(const Datum& datum)
    {
        Impl& impl = *impl_;
        impl.expansion_budget = 0;
        auto is_definition = [&impl](const Datum& form) {
            return is_pair(form) && impl.keyword_of(car(form)) == "define";
        };

        if (is_pair(datum) && impl.keyword_of(car(datum)) == "define-syntax") {
            if (!impl.definitions_open)
                throw SchemeException::Expander_Error("define-syntax must come before the first top-level expression");
            auto items = list_to_vector(datum);
            if (!items) impl.bad_syntax("malformed define-syntax", datum);
            impl.define_macro(*items, datum);
            return std::nullopt;  // 宏定义本身不产生表达式
        }

        try {
            Datum expanded = impl.expand(datum);
            if (!is_definition(expanded)) impl.definitions_open = false;  // 第一个普通表达式关闭定义区
            return expanded;
        } catch (...) {
            if (!is_definition(datum)) impl.definitions_open = false;
            throw;
        }
    }

    // 把新产生的别名交给 CompileEnv；只交增量，避免每次都复制整张表
    void Expander::register_aliases(Frame::CompileEnv& env) const
    {
        for (const auto& [introduced, original] : impl_->pending_aliases) env.add_alias(introduced, original);
        impl_->pending_aliases.clear();
    }
}
