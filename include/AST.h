// AST.h —— Stage 2：核心语法的 AST 节点（Analyzer 生产，Evaluator 消费）
//
// 设计原则（OurScheme §2 / Preview §6）：
//   * 只为"核心形式"建节点：常量、变量、if、begin、define、set!、lambda、调用。
//     quote 直接变成常量节点；let / cond / and / or 等派生形式由 Expander 先展开，
//     **不**在这里出现 —— 节点越少，Evaluator 越简单。
//   * 变量在分析期就解析成"词法地址"(depth, index)：
//       depth = 向外跳几层环境，index = 该层的第几个槽位。
//     运行时 Env::get(depth, index) 直接按地址取值，不再按名字查表。
//   * 每个节点只实现 eval（多态）；节点本身是不可变的，可以被多个闭包共享。
//
// 为什么要单独一个头文件：Analyzer.cpp 负责"造节点"，Evaluator.cpp 负责"节点怎么求值"，
// 两边都需要看到节点的数据成员。
#ifndef SCHEME_PRO_AST_H
#define SCHEME_PRO_AST_H

#include "Analyzer.h"
#include "Datum.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace AST {
    using Datum_Utility::Datum;

    // 42、#t、"hi"、#\a、3/4，以及 (quote datum) 的 datum
    struct ConstantNode final : ASTNodeBase {
        Datum value;
        explicit ConstantNode(Datum value) : value(std::move(value)) {}
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    // 变量引用：分析期已解析出词法地址
    struct VariableNode final : ASTNodeBase {
        std::string name;  // 只用于错误信息
        int depth;
        int index;
        VariableNode(std::string name, int depth, int index)
            : name(std::move(name)), depth(depth), index(index) {}
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    // (if test consequent [alternative])；缺省 alternative 时结果为 Void
    struct IfNode final : ASTNodeBase {
        ASTNode test;
        ASTNode consequent;
        std::optional<ASTNode> alternative;
        IfNode(ASTNode test, ASTNode consequent, std::optional<ASTNode> alternative)
            : test(std::move(test)), consequent(std::move(consequent)),
              alternative(std::move(alternative)) {}
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    // (begin e1 e2 ...)：至少一个表达式，返回最后一个的值
    struct BeginNode final : ASTNodeBase {
        std::vector<ASTNode> body;
        explicit BeginNode(std::vector<ASTNode> body) : body(std::move(body)) {}
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    // 顶层 (define name value)；(define (f x) ...) 在分析期已改写为绑定 lambda
    struct DefineNode final : ASTNodeBase {
        std::string name;
        int index;  // 全局环境中的槽位（depth 恒为 0：define 只允许在顶层）
        ASTNode value;
        DefineNode(std::string name, int index, ASTNode value)
            : name(std::move(name)), index(index), value(std::move(value)) {}
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    // (set! name value)：只能修改已存在的绑定
    struct SetNode final : ASTNodeBase {
        std::string name;
        int depth;
        int index;
        ASTNode value;
        SetNode(std::string name, int depth, int index, ASTNode value)
            : name(std::move(name)), depth(depth), index(index), value(std::move(value)) {}
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    // (lambda formals body ...)；formals 可以是 (x y)、(x . rest)、args 三种形状
    struct LambdaNode final : ASTNodeBase {
        std::vector<std::string> parameters;
        std::optional<std::string> rest_parameter;
        std::vector<ASTNode> body;
        LambdaNode(std::vector<std::string> parameters, std::optional<std::string> rest,
                   std::vector<ASTNode> body)
            : parameters(std::move(parameters)), rest_parameter(std::move(rest)), body(std::move(body)) {}
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };

    // (operator operand ...)
    struct ApplicationNode final : ASTNodeBase {
        ASTNode operator_;
        std::vector<ASTNode> operands;
        ApplicationNode(ASTNode op, std::vector<ASTNode> operands)
            : operator_(std::move(op)), operands(std::move(operands)) {}
        Evaluator::EvalResult eval(Frame::Env&, bool tail_position) const override;
    };
}

#endif
