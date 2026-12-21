// Analyzer.cpp —— Stage 2：Datum → 核心 AST
//
// Analyzer 只做"静态"工作，绝不执行程序：
//   1. 检查形状：(if #t 1 2 3)、(lambda (x x) x)、(begin) 等在这里就被拒绝；
//   2. 解析名字：每个变量引用都变成 CompileEnv 给出的词法地址 (depth, index)；
//   3. 生成 AST：交给 Evaluator 求值。
//
// 规则来源：OurScheme §2。几个容易漏的点：
//   * define 只能在顶层（顶层 begin 里也算顶层），lambda 体内的 define 报错；
//   * define 先"预留"名字再分析初值，所以 (define (fact n) ... (fact ...)) 能递归；
//     初值分析失败时要把预留的名字撤销（rollback），否则之后 (define x 99) 会被误判为重复定义；
//   * 同一全局名字重复 define 报错；但 lambda 参数遮蔽外层名字是合法的；
//   * 未绑定变量、set! 未绑定变量 都在分析期报错。
#include "Analyzer.h"
#include "AST.h"
#include "DatumHelpers.h"
#include "Exception.h"

#include <algorithm>
#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace AST {
    ASTNode::ASTNode(ASTNodeBase* value) : root(value) {}
    ASTNode::ASTNode(std::shared_ptr<ASTNodeBase> value) : root(std::move(value)) {}
    ASTNodeBase* ASTNode::operator->() const { return root.get(); }
    ASTNodeBase& ASTNode::operator*() const { return *root; }
    ASTNodeBase* ASTNode::get() const { return root.get(); }
}

namespace Analyzer {
    namespace {
        using namespace Datum_Utility;
        using namespace Datum_Utility::Helper;
        using AST::ASTNode;
        using Frame::CompileEnv;

        // TopLevel：直接位于顶层（或顶层 begin 内），允许 define。
        enum class Context { TopLevel, Expression };

        template <typename Node, typename... Args>
        ASTNode make_node(Args&&... args)
        {
            return ASTNode(std::make_shared<Node>(std::forward<Args>(args)...));
        }

        [[noreturn]] void bad_form(const std::string& message, const Datum& form)
        {
            throw SchemeException::Incorrect_Form(message + ": " + to_string(form));
        }

        ASTNode analyze_expression(const Datum& datum, CompileEnv& env, Context context);

        // 特殊形式必须是 proper list：(if #t 1 . 2) 在这里统一拒绝。
        std::vector<Datum> form_items(const Datum& form)
        {
            auto items = list_to_vector(form);
            if (!items) bad_form("special form or call must be a proper list", form);
            return std::move(*items);
        }

        // ---------- lambda 参数表 ----------
        struct Formals {
            std::vector<std::string> parameters;
            std::optional<std::string> rest;
        };

        // 支持三种形状：(x y)、(x . rest)、args。参数必须是符号且互不重复。
        Formals parse_formals(const Datum& formals_datum)
        {
            Formals formals;
            std::unordered_set<std::string> seen;
            auto add_name = [&](const Datum& name) -> std::string {
                if (!is_symbol(name)) bad_form("lambda parameter must be a symbol", name);
                const std::string& text = symbol_name(name);
                if (!seen.insert(text).second) bad_form("duplicate lambda parameter", name);
                return text;
            };

            Datum current = formals_datum;
            while (is_pair(current)) {
                formals.parameters.push_back(add_name(car(current)));
                current = cdr(current);
            }
            if (!is_nil(current)) formals.rest = add_name(current);  // (x . rest) 或 args
            return formals;
        }

        // 新建一层编译期环境，参数按顺序占据槽位 0,1,2...，rest 参数排在最后。
        // 运行时 ClosureProcedure::apply 必须按**同样的顺序**把实参放进新 Env。
        ASTNode analyze_lambda_parts(const Datum& formals_datum, const std::vector<Datum>& body,
                                     CompileEnv& env, const Datum& form)
        {
            if (body.empty()) bad_form("lambda needs at least one body expression", form);
            Formals formals = parse_formals(formals_datum);

            std::vector<std::string> names = formals.parameters;
            if (formals.rest) names.push_back(*formals.rest);
            CompileEnv local(&env, names);

            std::vector<ASTNode> body_nodes;
            for (const Datum& expression : body)
                body_nodes.push_back(analyze_expression(expression, local, Context::Expression));
            return make_node<AST::LambdaNode>(std::move(formals.parameters), std::move(formals.rest),
                                              std::move(body_nodes));
        }

        // ---------- 各特殊形式 ----------
        ASTNode analyze_quote(const std::vector<Datum>& items, const Datum& form)
        {
            if (items.size() != 2) bad_form("quote takes exactly one datum", form);
            return make_node<AST::ConstantNode>(items[1]);  // 数据原样保存，不分析内部
        }

        ASTNode analyze_if(const std::vector<Datum>& items, const Datum& form, CompileEnv& env)
        {
            if (items.size() != 3 && items.size() != 4) bad_form("if takes a test, a consequent and an optional alternative", form);
            ASTNode test = analyze_expression(items[1], env, Context::Expression);
            ASTNode consequent = analyze_expression(items[2], env, Context::Expression);
            std::optional<ASTNode> alternative;
            if (items.size() == 4) alternative = analyze_expression(items[3], env, Context::Expression);
            return make_node<AST::IfNode>(std::move(test), std::move(consequent), std::move(alternative));
        }

        ASTNode analyze_begin(const std::vector<Datum>& items, const Datum& form, CompileEnv& env, Context context)
        {
            if (items.size() < 2) bad_form("begin needs at least one expression", form);
            std::vector<ASTNode> body;
            // 顶层 begin 内的 define 仍算顶层定义，所以把 context 原样传下去。
            for (size_t i = 1; i < items.size(); ++i) body.push_back(analyze_expression(items[i], env, context));
            return make_node<AST::BeginNode>(std::move(body));
        }

        ASTNode analyze_define(const std::vector<Datum>& items, const Datum& form, CompileEnv& env, Context context)
        {
            if (context != Context::TopLevel || !env.is_global()) bad_form("define is only allowed at top level", form);
            if (items.size() < 3) bad_form("define needs a target and a value", form);

            // (define name value) 或 (define (name . formals) body ...)
            const Datum& target = items[1];
            const bool procedure_shorthand = is_pair(target);
            const Datum& name_datum = procedure_shorthand ? car(target) : target;
            if (!is_symbol(name_datum)) bad_form("define target must be a symbol", form);
            if (!procedure_shorthand && items.size() != 3) bad_form("define takes exactly one value", form);

            const std::string& name = symbol_name(name_datum);
            if (std::find(env.local_vars.begin(), env.local_vars.end(), name) != env.local_vars.end())
                throw SchemeException::Double_Definition("duplicate top-level definition of '" + name + "'");

            // 先预留名字：初值里可以递归引用自己。
            const int index = env.add(name).second;
            try {
                ASTNode value = procedure_shorthand
                    ? analyze_lambda_parts(cdr(target), std::vector<Datum>(items.begin() + 2, items.end()), env, form)
                    : analyze_expression(items[2], env, Context::Expression);
                return make_node<AST::DefineNode>(name, index, std::move(value));
            } catch (...) {
                env.remove_last();  // rollback：分析失败的定义不应留下名字
                throw;
            }
        }

        ASTNode analyze_set(const std::vector<Datum>& items, const Datum& form, CompileEnv& env)
        {
            if (items.size() != 3) bad_form("set! takes a variable and a value", form);
            if (!is_symbol(items[1])) bad_form("set! target must be a symbol", form);
            const std::string& name = symbol_name(items[1]);
            const auto [depth, index] = env.resolve(name);
            if (depth < 0) throw SchemeException::Analyzer_Error("set! of unbound variable '" + name + "'");
            ASTNode value = analyze_expression(items[2], env, Context::Expression);
            return make_node<AST::SetNode>(name, depth, index, std::move(value));
        }

        ASTNode analyze_lambda(const std::vector<Datum>& items, const Datum& form, CompileEnv& env)
        {
            if (items.size() < 3) bad_form("lambda needs formals and a body", form);
            return analyze_lambda_parts(items[1], std::vector<Datum>(items.begin() + 2, items.end()), env, form);
        }

        ASTNode analyze_application(const std::vector<Datum>& items, CompileEnv& env)
        {
            ASTNode op = analyze_expression(items[0], env, Context::Expression);
            std::vector<ASTNode> operands;
            for (size_t i = 1; i < items.size(); ++i)
                operands.push_back(analyze_expression(items[i], env, Context::Expression));
            return make_node<AST::ApplicationNode>(std::move(op), std::move(operands));
        }

        ASTNode analyze_variable(const Datum& symbol, CompileEnv& env)
        {
            const std::string& name = symbol_name(symbol);
            const auto [depth, index] = env.resolve(name);
            if (depth < 0) throw SchemeException::Analyzer_Error("unbound variable '" + name + "'");
            return make_node<AST::VariableNode>(name, depth, index);
        }

        ASTNode analyze_expression(const Datum& datum, CompileEnv& env, Context context)
        {
            switch (datum.getType()) {
                case Datum_Type::D_Boolean:
                case Datum_Type::D_Integer:
                case Datum_Type::D_Rational:
                case Datum_Type::D_Character:
                case Datum_Type::D_String:
                    return make_node<AST::ConstantNode>(datum);  // 自求值字面量
                case Datum_Type::D_Symbol:
                    return analyze_variable(datum, env);
                case Datum_Type::D_NIL:
                    bad_form("empty combination is not an expression (did you mean '()?)", datum);
                case Datum_Type::D_Pair:
                    break;
                default:
                    bad_form("cannot analyze this datum as an expression", datum);
            }

            const std::vector<Datum> items = form_items(datum);
            const Datum& head = items.front();
            // 关键字是保留字：本项目不支持用局部变量遮蔽 if / lambda 等关键字。
            if (is_symbol(head)) {
                const std::string& keyword = symbol_name(head);
                if (keyword == "quote") return analyze_quote(items, datum);
                if (keyword == "if") return analyze_if(items, datum, env);
                if (keyword == "begin") return analyze_begin(items, datum, env, context);
                if (keyword == "define") return analyze_define(items, datum, env, context);
                if (keyword == "set!") return analyze_set(items, datum, env);
                if (keyword == "lambda") return analyze_lambda(items, datum, env);
            }
            return analyze_application(items, env);
        }
    }

    AST::ASTNode analyze(const Datum_Utility::Datum& datum, Frame::CompileEnv& env)
    {
        return analyze_expression(datum, env, Context::TopLevel);
    }
}
