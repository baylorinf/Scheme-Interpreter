// Bonus 选择：A 尾递归（src/Evaluator.cpp 的 TailCall 蹦床）、B 垃圾回收（src/GarbageCollector.cpp）、D Git 历史；验收见 test/bonus/README.md
// main.cpp —— Stage 5：交互循环（REPL = Read-Eval-Print Loop），已接入 Expander
//
// 流水线：Reader → Expander → Analyzer → Evaluator → 打印
//
// 要点（README Subtask 4）：
//   * 编译期环境、运行时全局环境在循环外创建一次，跨输入保留：(define x 10) 后 (+ x 1) 得 11；
//   * 结果写 std::cout，诊断写 std::cerr；一条表达式出错后继续处理下一条；EOF 时 return 0；
//   * 交互终端：先打印提示符并 flush，再阻塞等待输入；
//     管道 / 重定向：不打印提示符，自动化测试才能可靠解析输出。
#include "Analyzer.h"
#include "Evaluator.h"
#include "Expander.h"
#include "Exception.h"
#include "Frame.h"
#include "Reader.h"

#include <cstdio>
#include <iostream>
#include <memory>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace {
    bool stdin_is_terminal()
    {
#ifdef _WIN32
        return _isatty(_fileno(stdin)) != 0;
#else
        return isatty(fileno(stdin)) != 0;
#endif
    }

    // 跳过空白和注释；返回 false 表示已到 EOF（正常结束，而不是"不完整的 datum"）
    bool skip_to_next_datum(Reader::CharStream& input)
    {
        for (;;) {
            const int ch = input.peek();
            if (ch == -1) return false;
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v') {
                input.get();
            } else if (ch == ';') {
                while (input.peek() != -1 && input.get() != '\n') {}
            } else {
                return true;
            }
        }
    }

    // Reader 出错后，丢弃当前行剩余内容再继续，避免在同一段坏输入上反复报错
    void discard_line(Reader::CharStream& input)
    {
        while (input.peek() != -1 && input.get() != '\n') {}
    }
}

// Bonus: A（尾递归）、B（垃圾回收）、D（Git 历史）
int main()
{
    const bool interactive = stdin_is_terminal();
    Reader::CharStream input(std::cin);
    Frame::CompileEnv compile_env;
    std::shared_ptr<Frame::Env> global_env = Evaluator::make_global_environment(compile_env);
    Expander::Expander expander;  // 宏表等状态要跨输入保留，所以也只建一次

    for (;;) {
        if (interactive) std::cout << "scheme> " << std::flush;  // 先提示，再阻塞
        if (!skip_to_next_datum(input)) break;                     // EOF：正常退出

        Datum_Utility::Datum source(Datum_Utility::NilAccessor::nil_datum());
        try {
            source = Reader::read_datum(input);
        } catch (const SchemeException::Reader_Error& error) {
            std::cerr << "Reader error: " << error.what() << '\n';
            if (input.peek() == -1) break;  // 不完整的 datum 一直读到了 EOF，没有可恢复的输入
            discard_line(input);
            continue;
        }

        try {
            const auto expanded = expander.expand_top_level(source);
            // 宏定义只登记规则、不产生表达式：不分析、不打印
            expander.register_aliases(compile_env);
            if (!expanded) continue;
            const AST::ASTNode ast = Analyzer::analyze(*expanded, compile_env);
            const Datum_Utility::Datum value = Evaluator::evaluate(*ast, *global_env, true);
            if (value.getType() != Datum_Utility::Datum_Type::D_Void) {
                value.base->write(std::cout);
                std::cout << '\n';
            }
        } catch (const std::exception& error) {
            // write 可能已经输出了一半，先把 stdout 刷出去，保证输出顺序可读
            std::cout << std::flush;
            std::cerr << "Error: " << error.what() << '\n';
        }
    }
    if (interactive) std::cout << '\n';
    return 0;
}
