// Evaluator.cpp —— Stage 6：在 Stage 3 的基础上加入尾调用优化（Bonus A，proper tail recursion）
//
// 思路：trampoline（蹦床）。
//   * 位于尾位置的调用不在 C++ 里直接递归，而是返回 EvalResult(TailCall{过程, 实参, 环境})；
//   * evaluate()/apply() 里有一个 while 循环：只要拿到的是 TailCall，就在**同一层** C++ 栈帧里
//     继续调用下一个过程，直到得到真正的值 Datum。
//   * 尾位置的传播：顶层表达式、过程体最后一个表达式是尾位置；if 把尾位置传给被选中的分支，
//     begin 传给最后一个表达式；运算符、运算对象、define/set! 的值都不是尾位置。
//     cond / and / or / let / 宏展开后都变成 if / begin / lambda 调用，所以自动获得同样的性质。
// 与 Stage 3 的差异只在：ClosureProcedure::apply、evaluate、apply、IfNode/BeginNode（不变）、ApplicationNode。
//
// ----（以下为 Stage 3 原说明）----
// 本文件分四块：
//   1. EvalResult / ProcedureDatum 等官方接口的实现
//   2. 过程调用：PrimitiveProcedure::apply、ClosureProcedure::apply、Evaluator::apply
//   3. 每种 AST 节点的 eval（多态求值的核心）
//   4. 全局环境与原语：数值（整数 + 精确有理数）、列表、谓词、输出
//
// Stage 3 对 tail_position 的约定（README "不实现尾递归优化时如何使用接口"）：
//   * 所有 eval 都只返回 EvalResult(Datum)，从不产生 TailCall；
//   * tail_position 参数照传，但不影响行为；
//   * evaluate() 若意外拿到 TailCall，明确报错而不是伪造结果。
#include "Evaluator.h"
#include "AST.h"
#include "DatumHelpers.h"
#include "Exception.h"
#include "GarbageCollector.h"

#include <cstdint>
#include <iostream>
#include <limits>
#include <numeric>
#include <ostream>
#include <stdexcept>
#include <utility>

namespace Evaluator {
    using namespace Datum_Utility::Helper;

    // =====================================================================
    // 1. 官方接口
    // =====================================================================
    EvalResult::EvalResult(Datum value) : result(std::move(value)) {}
    EvalResult::EvalResult(TailCall call) : result(std::move(call)) {}
    EvalResult EvalResult::tail_call(Datum procedure, std::vector<Datum> arguments,
                                     std::shared_ptr<Env> environment)
    {
        return TailCall{std::move(procedure), std::move(arguments), std::move(environment)};
    }

    ProcedureDatum::ProcedureDatum(Datum_Type type) : DatumBase(type) {}
    void ProcedureDatum::write(std::ostream& output) const { output << "#<procedure>"; }

    // =====================================================================
    // 2. 过程调用
    // =====================================================================
    PrimitiveProcedure::PrimitiveProcedure(
        std::string name, std::function<Datum(const std::vector<Datum>&)> function)
        : ProcedureDatum(Datum_Type::D_Primitive), name(std::move(name)),
          function(std::move(function)) {}

    EvalResult PrimitiveProcedure::apply(const std::vector<Datum>& arguments, Env&) const
    {
        // 参数个数和类型检查都包在 function 里（见第 4 部分的 primitive() 包装）
        return EvalResult(function(arguments));
    }

    ClosureProcedure::ClosureProcedure(std::vector<std::string> parameters,
                                       std::optional<std::string> rest_parameter,
                                       std::vector<ASTNode> body,
                                       std::shared_ptr<Env> captured_environment)
        : ProcedureDatum(Datum_Type::D_Closure), parameters(std::move(parameters)),
          rest_parameter(std::move(rest_parameter)), body(std::move(body)),
          captured_environment(std::move(captured_environment)) {}

    EvalResult ClosureProcedure::apply(const std::vector<Datum>& arguments, Env&) const
    {
        // 第二个参数是"调用处"环境，闭包用不到：静态作用域只看定义处（captured_environment）
        const size_t required = parameters.size();
        if (arguments.size() < required || (!rest_parameter && arguments.size() > required))
            throw SchemeException::Evaluator_Error(
                "procedure expects " + std::string(rest_parameter ? "at least " : "") +
                std::to_string(required) + " argument(s), got " + std::to_string(arguments.size()));

        // Bonus B：此刻实参、闭包和各层环境都由 C++ 栈上的 shared_ptr 持有，可以安全回收
        GarbageCollector::allocated(1 + arguments.size());

        // 新帧的槽位顺序 = Analyzer 中 CompileEnv(&env, names) 的顺序：固定参数，然后 rest
        auto frame = std::make_shared<Env>(captured_environment);
        for (size_t i = 0; i < required; ++i) frame->add(arguments[i]);
        if (rest_parameter)
            frame->add(list_from(std::vector<Datum>(arguments.begin() + static_cast<long>(required), arguments.end())));

        for (size_t i = 0; i + 1 < body.size(); ++i) evaluate(*body[i], *frame, false);
        // Stage 6：最后一个表达式在尾位置，直接把它的 EvalResult（可能是 TailCall）交回给蹦床
        return body.back()->eval(*frame, true);
    }

    namespace {
        std::shared_ptr<ProcedureDatum> as_procedure(const Datum& value)
        {
            if (!is(value, Datum_Type::D_Primitive) && !is(value, Datum_Type::D_Closure))
                throw SchemeException::Unexpected_Type("attempt to call a non-procedure: " + to_string(value));
            return as<ProcedureDatum>(value);
        }

        // Stage 6：蹦床循环。每轮最多一次 apply，调用链再长也只占用常数层 C++ 栈。
        Datum unwrap(EvalResult result)
        {
            while (auto* call = std::get_if<TailCall>(&result.result)) {
                TailCall next = std::move(*call);  // 先搬走，再覆盖 result
                result = as_procedure(next.procedure)->apply(next.arguments, *next.environment);
            }
            return std::get<Datum>(std::move(result.result));
        }
    }

    Datum evaluate(const ASTNodeBase& node, Env& env, bool tail_position)
    {
        return unwrap(node.eval(env, tail_position));
    }

    Datum apply(const Datum& procedure, const std::vector<Datum>& arguments, Env& env)
    {
        return unwrap(as_procedure(procedure)->apply(arguments, env));
    }
}

// =====================================================================
// 3. AST 节点求值
// =====================================================================
namespace AST {
    using Evaluator::EvalResult;
    using namespace Datum_Utility;
    using namespace Datum_Utility::Helper;

    namespace {
        // Scheme 中只有 #f 为假：0、()、"" 都是真
        bool truthy(const Datum& value)
        {
            return !(is(value, Datum_Type::D_Boolean) && !as<BooleanDatum>(value)->value);
        }
    }

    EvalResult ConstantNode::eval(Frame::Env&, bool) const { return EvalResult(value); }

    EvalResult VariableNode::eval(Frame::Env& env, bool) const
    {
        try {
            return EvalResult(env.get(depth, index));
        } catch (const SchemeException::Evaluator_Error&) {
            throw SchemeException::Evaluator_Error("variable '" + name + "' used before it has a value");
        }
    }

    EvalResult IfNode::eval(Frame::Env& env, bool tail_position) const
    {
        // 只求值被选中的分支：(if #t 10 (/ 1 0)) 不会除零
        if (truthy(Evaluator::evaluate(*test, env, false)))
            return consequent->eval(env, tail_position);
        if (alternative) return (*alternative)->eval(env, tail_position);
        return EvalResult(make_void());
    }

    EvalResult BeginNode::eval(Frame::Env& env, bool tail_position) const
    {
        for (size_t i = 0; i + 1 < body.size(); ++i) Evaluator::evaluate(*body[i], env, false);
        return body.back()->eval(env, tail_position);
    }

    EvalResult DefineNode::eval(Frame::Env& env, bool) const
    {
        env.define(index, Evaluator::evaluate(*value, env, false));
        return EvalResult(make_void());
    }

    EvalResult SetNode::eval(Frame::Env& env, bool) const
    {
        env.set(depth, index, Evaluator::evaluate(*value, env, false));
        return EvalResult(make_void());
    }

    EvalResult LambdaNode::eval(Frame::Env& env, bool) const
    {
        // 捕获"定义时"的环境：shared_from_this 要求 env 本身由 shared_ptr 管理
        //（全局环境和每个调用帧都是 make_shared 出来的）
        return EvalResult(Datum(std::make_shared<Evaluator::ClosureProcedure>(
            parameters, rest_parameter, body, env.shared_from_this())));
    }

    EvalResult ApplicationNode::eval(Frame::Env& env, bool tail_position) const
    {
        // 先求值运算符，再从左到右求值运算对象
        Datum procedure = Evaluator::evaluate(*operator_, env, false);
        std::vector<Datum> arguments;
        arguments.reserve(operands.size());
        for (const ASTNode& operand : operands) arguments.push_back(Evaluator::evaluate(*operand, env, false));
        // Stage 6：尾位置不立即调用，而是把"下一步要做的调用"交给外层蹦床
        if (tail_position) return EvalResult::tail_call(std::move(procedure), std::move(arguments), env.shared_from_this());
        return EvalResult(Evaluator::apply(procedure, arguments, env));
    }
}

// =====================================================================
// 4. 全局环境与原语
// =====================================================================
namespace Evaluator {
    namespace {
        using Arguments = std::vector<Datum>;
        using Function = std::function<Datum(const Arguments&)>;
        constexpr int unlimited = -1;

        [[noreturn]] void type_error(const std::string& who, const std::string& expected, const Datum& got)
        {
            throw SchemeException::Unexpected_Type(who + ": expected " + expected + ", got " + to_string(got));
        }

        // 把"参数个数检查"统一包在原语外面，每个原语只关心自己的逻辑
        Function primitive(std::string name, int min_args, int max_args, Function body)
        {
            return [name = std::move(name), min_args, max_args, body = std::move(body)](const Arguments& args) {
                const int count = static_cast<int>(args.size());
                if (count < min_args || (max_args != unlimited && count > max_args))
                    throw SchemeException::Evaluator_Error(name + ": wrong number of arguments (" + std::to_string(count) + ")");
                return body(args);
            };
        }

        // ---------------- 数值 ----------------
        // 统一用 int64 分子 / 分母（分母恒 > 0）做运算，最后约分并检查是否落回 32 位 int。
        // 因为每一步结果都被压回 int 范围，两个 int 相乘不会超过 int64，交叉相乘相加也不会。
        struct Number {
            std::int64_t numerator;
            std::int64_t denominator;
        };

        Number to_number(const Datum& value, const std::string& who)
        {
            if (is(value, Datum_Type::D_Integer)) return {as<IntegerDatum>(value)->value, 1};
            if (is(value, Datum_Type::D_Rational)) {
                const auto [n, d] = as<RationalNumberDatum>(value)->value;
                return {n, d};
            }
            type_error(who, "a number", value);
        }

        Datum make_number(std::int64_t numerator, std::int64_t denominator)
        {
            if (denominator == 0) throw SchemeException::Evaluator_Error("division by zero");
            if (denominator < 0) {
                numerator = -numerator;
                denominator = -denominator;
            }
            const std::int64_t divisor = std::gcd(numerator < 0 ? -numerator : numerator, denominator);
            numerator /= divisor;  // gcd(0, d) = d，0 会被规范成 0/1
            denominator /= divisor;
            constexpr std::int64_t lo = std::numeric_limits<int>::min();
            constexpr std::int64_t hi = std::numeric_limits<int>::max();
            if (numerator < lo || numerator > hi || denominator > hi)
                throw SchemeException::Evaluator_Error("arithmetic result out of 32-bit range");
            if (denominator == 1) return make_integer(static_cast<int>(numerator));
            return make_rational(static_cast<int>(numerator), static_cast<int>(denominator));
        }

        Number add(Number a, Number b) { return {a.numerator * b.denominator + b.numerator * a.denominator, a.denominator * b.denominator}; }
        Number sub(Number a, Number b) { return {a.numerator * b.denominator - b.numerator * a.denominator, a.denominator * b.denominator}; }
        Number mul(Number a, Number b) { return {a.numerator * b.numerator, a.denominator * b.denominator}; }
        Number div(Number a, Number b)
        {
            if (b.numerator == 0) throw SchemeException::Evaluator_Error("division by zero");
            return {a.numerator * b.denominator, a.denominator * b.numerator};
        }

        // 每做一次二元运算就规范化一次，保证下一步的输入仍在 int 范围内
        Number normalize(Number value)
        {
            Datum checked = make_number(value.numerator, value.denominator);
            return to_number(checked, "normalize");
        }

        // 左折叠：(- 10 3 2) = (10 - 3) - 2；单参数时 (- x) = 0 - x，(/ x) = 1 / x
        Function arithmetic(const std::string& name, Number identity, Number (*op)(Number, Number), int min_args)
        {
            return primitive(name, min_args, unlimited, [name, identity, op](const Arguments& args) {
                std::vector<Number> values;
                for (const Datum& arg : args) values.push_back(to_number(arg, name));
                if (values.empty()) return make_number(identity.numerator, identity.denominator);
                Number result = values.size() == 1 ? identity : values.front();
                for (size_t i = values.size() == 1 ? 0 : 1; i < values.size(); ++i) result = normalize(op(result, values[i]));
                return make_number(result.numerator, result.denominator);
            });
        }

        // 比较：a/b < c/d  <=>  a*d < c*b（分母都为正）。要求至少两个参数（(< 1) 报错）。
        Function comparison(const std::string& name, bool (*holds)(std::int64_t, std::int64_t))
        {
            return primitive(name, 2, unlimited, [name, holds](const Arguments& args) {
                std::vector<Number> values;
                for (const Datum& arg : args) values.push_back(to_number(arg, name));  // 先全部检查类型
                for (size_t i = 0; i + 1 < values.size(); ++i) {
                    const Number a = values[i], b = values[i + 1];
                    if (!holds(a.numerator * b.denominator, b.numerator * a.denominator)) return make_boolean(false);
                }
                return make_boolean(true);
            });
        }

        // ---------------- 相等性 ----------------
        // eq?：整数 / 布尔 / 符号按值，空表是单例，其余按对象身份（指针）
        bool eq(const Datum& a, const Datum& b)
        {
            if (a.getType() != b.getType()) return false;
            switch (a.getType()) {
                case Datum_Type::D_Integer: return as<IntegerDatum>(a)->value == as<IntegerDatum>(b)->value;
                case Datum_Type::D_Boolean: return as<BooleanDatum>(a)->value == as<BooleanDatum>(b)->value;
                case Datum_Type::D_Symbol: return symbol_name(a) == symbol_name(b);
                case Datum_Type::D_NIL: return true;
                default: return a.base == b.base;
            }
        }

        // equal?：结构比较。cdr 方向用循环而不是递归，长列表不会爆栈。
        bool equal(Datum a, Datum b)
        {
            for (;;) {
                if (is_number(a) && is_number(b)) {
                    const Number x = to_number(a, "equal?"), y = to_number(b, "equal?");
                    return x.numerator == y.numerator && x.denominator == y.denominator;
                }
                if (a.getType() != b.getType()) return false;
                switch (a.getType()) {
                    case Datum_Type::D_String: return as<StringDatum>(a)->value == as<StringDatum>(b)->value;
                    case Datum_Type::D_Character: return as<CharacterDatum>(a)->value == as<CharacterDatum>(b)->value;
                    case Datum_Type::D_Pair:
                        if (!equal(car(a), car(b))) return false;
                        a = cdr(a);
                        b = cdr(b);
                        continue;
                    default: return eq(a, b);
                }
            }
        }

        bool is_proper_list(Datum value)
        {
            while (is_pair(value)) value = cdr(value);
            return is_nil(value);
        }

        const Datum& pair_argument(const std::string& who, const Datum& value)
        {
            if (!is_pair(value)) type_error(who, "a pair", value);
            return value;
        }

        Function predicate(const std::string& name, bool (*test)(const Datum&))
        {
            return primitive(name, 1, 1, [test](const Arguments& args) { return make_boolean(test(args[0])); });
        }

        std::vector<std::pair<std::string, Function>> primitives()
        {
            std::vector<std::pair<std::string, Function>> table;
            auto def = [&table](const std::string& name, Function function) { table.emplace_back(name, std::move(function)); };

            def("+", arithmetic("+", {0, 1}, add, 0));
            def("*", arithmetic("*", {1, 1}, mul, 0));
            def("-", arithmetic("-", {0, 1}, sub, 1));
            def("/", arithmetic("/", {1, 1}, div, 1));

            def("=", comparison("=", [](std::int64_t a, std::int64_t b) { return a == b; }));
            def("<", comparison("<", [](std::int64_t a, std::int64_t b) { return a < b; }));
            def(">", comparison(">", [](std::int64_t a, std::int64_t b) { return a > b; }));
            def("<=", comparison("<=", [](std::int64_t a, std::int64_t b) { return a <= b; }));
            def(">=", comparison(">=", [](std::int64_t a, std::int64_t b) { return a >= b; }));

            def("cons", primitive("cons", 2, 2, [](const Arguments& args) {
                GarbageCollector::allocated(1);
                return cons(args[0], args[1]);
            }));
            def("car", primitive("car", 1, 1, [](const Arguments& args) { return car(pair_argument("car", args[0])); }));
            def("cdr", primitive("cdr", 1, 1, [](const Arguments& args) { return cdr(pair_argument("cdr", args[0])); }));
            def("list", primitive("list", 0, unlimited, [](const Arguments& args) {
                GarbageCollector::allocated(args.size());
                return list_from(args);
            }));

            def("pair?", predicate("pair?", [](const Datum& v) { return is_pair(v); }));
            def("null?", predicate("null?", [](const Datum& v) { return is_nil(v); }));
            def("list?", predicate("list?", [](const Datum& v) { return is_proper_list(v); }));
            def("not", predicate("not", [](const Datum& v) { return is(v, Datum_Type::D_Boolean) && !as<BooleanDatum>(v)->value; }));
            def("boolean?", predicate("boolean?", [](const Datum& v) { return is(v, Datum_Type::D_Boolean); }));
            def("number?", predicate("number?", [](const Datum& v) { return is_number(v); }));
            def("symbol?", predicate("symbol?", [](const Datum& v) { return is_symbol(v); }));
            def("eq?", primitive("eq?", 2, 2, [](const Arguments& args) { return make_boolean(eq(args[0], args[1])); }));
            def("equal?", primitive("equal?", 2, 2, [](const Arguments& args) { return make_boolean(equal(args[0], args[1])); }));

            // write 不换行；newline 只输出 '\n'。两者都返回 Void，REPL 不会再打印它们的结果。
            def("write", primitive("write", 1, 1, [](const Arguments& args) {
                args[0].base->write(std::cout);
                return make_void();
            }));
            def("newline", primitive("newline", 0, 0, [](const Arguments&) {
                std::cout << '\n';
                return make_void();
            }));
            return table;
        }
    }

    // 编译期环境和运行时全局帧必须"同一个名字占同一个槽位"：
    // 每登记一个原语名，就把它的值写到 CompileEnv::add 返回的那个 index 上。
    std::shared_ptr<Env> make_global_environment(CompileEnv& compile_env)
    {
        auto global = std::make_shared<Env>();
        for (auto& [name, function] : primitives()) {
            const int index = compile_env.add(name).second;
            global->define(index, Datum(std::make_shared<PrimitiveProcedure>(name, std::move(function))));
        }
        return global;
    }
}
