// Reader.cpp —— Stage 1b：完整 Reader（字符流 → Datum）
//
// 职责只有一个：把字符按 OurScheme §1 的词法规则组装成 Datum。
// Reader **不求值**：(+ 2 3) 读出来仍是三元素列表，'x 读成 (quote x)。
//
// 整体结构（自顶向下读）：
//   read_datum            根据第一个字符分派：( ) ' " #\ 或普通 token
//     ├─ read_list        读到配对的 ')'，处理 dotted tail
//     ├─ read_string      处理 \n \t \\ \" 四种转义
//     ├─ read_character   #\x 形式
//     └─ parse_atom       token → 布尔 / 数字 / 符号
//          ├─ Lexer::validNumber   数字 token（含 #b #o #d #x 前缀、有理数）
//          └─ Lexer::validSymbol   标识符规则
//
// 关键约定：peek() 只看不吃，get() 才消费。永远先 peek 决定分支，再 get。
#include "Reader.h"
#include "DatumHelpers.h"
#include "Exception.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <numeric>
#include <string_view>

namespace Lexer {
    namespace {
        // OurScheme：WHITESPACE := ' ' | '\t' | '\r' | '\n' 及其他 ASCII 空白
        bool is_space(int ch)
        {
            return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
        }
    }

    bool CharSets::is_digit(char ch) { return ch >= '0' && ch <= '9'; }

    bool CharSets::is_hex_digit(char ch)
    {
        return is_digit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    }

    // INITIAL := [A-Za-z] | [!$%&*/:<=>?^_~]
    // 注意不用 std::isalpha：它受 locale 影响，且对负的 char 是未定义行为。
    bool CharSets::is_initial(char ch)
    {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               std::string_view("!$%&*/:<=>?^_~").find(ch) != std::string_view::npos;
    }

    // SPECIAL_SUBSEQ := [+.\-@]
    bool CharSets::is_special_subsequent(char ch)
    {
        return std::string_view("+-.@").find(ch) != std::string_view::npos;
    }

    // PECULIAR := '+' | '-'（只能单独成为一个 token）
    bool CharSets::is_peculiar_identifier(char ch) { return ch == '+' || ch == '-'; }

    // DELIM := EOF | WHITESPACE | '(' | ')' | '"' | ';' | '\''
    // EOF 不是 char，由调用者单独判断。
    bool CharSets::is_delimiter(char ch)
    {
        return is_space(static_cast<unsigned char>(ch)) ||
               std::string_view("()\";'").find(ch) != std::string_view::npos;
    }

    // SYMBOL_TOKEN := IDENTIFIER | PECULIAR | ELLIPSIS
    bool validSymbol(const std::string& token)
    {
        if (token.empty()) return false;
        if (token == "...") return true;
        if (token.size() == 1 && CharSets::is_peculiar_identifier(token.front())) return true;
        if (!CharSets::is_initial(token.front())) return false;
        return std::all_of(token.begin() + 1, token.end(), [](char ch) {
            return CharSets::is_initial(ch) || CharSets::is_digit(ch) ||
                   CharSets::is_special_subsequent(ch);
        });
    }

    // 判断 ch 是否是 radix 进制下的合法数字。
    bool digit_check(size_t radix, char ch)
    {
        size_t value = 0;
        if (CharSets::is_digit(ch)) value = static_cast<size_t>(ch - '0');
        else if (ch >= 'a' && ch <= 'f') value = static_cast<size_t>(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') value = static_cast<size_t>(ch - 'A' + 10);
        else return false;
        return value < radix;
    }

    namespace {
        int digit_value(char ch)
        {
            if (CharSets::is_digit(ch)) return ch - '0';
            if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
            return ch - 'A' + 10;
        }

        // 读一段无符号数字串，返回其数值（用 int64 累加，超过 limit 立即报错，避免溢出 UB）。
        // limit 对分子是 2^31（允许 -2147483648），对分母是 2^31-1。
        std::int64_t parse_digits(std::string_view digits, size_t radix, std::int64_t limit)
        {
            if (digits.empty())
                throw SchemeException::Invalid_Token("number has an empty digit sequence");
            std::int64_t value = 0;
            for (char ch : digits) {
                if (!digit_check(radix, ch))
                    throw SchemeException::Invalid_Token(
                        std::string("invalid digit '") + ch + "' for radix " + std::to_string(radix));
                value = value * static_cast<std::int64_t>(radix) + digit_value(ch);
                if (value > limit)
                    throw SchemeException::Invalid_Token("number literal out of 32-bit range");
            }
            return value;
        }

        // 一个 token 是否"看起来是数字"：
        //   * 以 #b #o #d #x 开头 —— 一定按数字解析（出错就报错）；
        //   * 以数字开头，或以 +/- 紧跟数字开头 —— 也按数字解析。
        // 这样单独的 + / - 留给符号规则，而 12abc、+5x 会被判成"坏数字"而不是静默截断。
        bool looks_like_number(const std::string& token)
        {
            if (token.size() >= 2 && token[0] == '#') return std::string_view("bodx").find(token[1]) != std::string_view::npos;
            if (token.empty()) return false;
            if (CharSets::is_digit(token[0])) return true;
            return token.size() >= 2 && (token[0] == '+' || token[0] == '-') && CharSets::is_digit(token[1]);
        }
    }

    // NUMBER := [RADIX] [SIGN] DIGIT+ [ '/' DIGIT+ ]
    // 返回：nullopt = 不是数字 token；int = 整数；pair = 已约分、分母 > 1 的有理数。
    // 是数字 token 但不合法（非法数字、分母为 0、溢出、尾部垃圾）时抛 Reader_Error。
    std::optional<std::variant<int, std::pair<int, int>>> validNumber(const std::string& token)
    {
        if (!looks_like_number(token)) return std::nullopt;

        std::string_view rest(token);
        size_t radix = 10;
        if (rest.front() == '#') {  // 前缀只认小写，looks_like_number 已保证 rest[1] ∈ "bodx"
            radix = rest[1] == 'b' ? 2 : rest[1] == 'o' ? 8 : rest[1] == 'd' ? 10 : 16;
            rest.remove_prefix(2);
        }

        bool negative = false;
        if (!rest.empty() && (rest.front() == '+' || rest.front() == '-')) {
            negative = rest.front() == '-';
            rest.remove_prefix(1);
        }

        const auto slash = rest.find('/');
        constexpr std::int64_t int_max = std::numeric_limits<int>::max();
        // 分子允许到 2^31（只在负数时合法），分母不带符号且 <= INT_MAX。
        std::int64_t numerator = parse_digits(rest.substr(0, slash), radix, int_max + 1);
        if (negative) numerator = -numerator;
        if (numerator > int_max)
            throw SchemeException::Invalid_Token("number literal out of 32-bit range: " + token);

        if (slash == std::string_view::npos) return static_cast<int>(numerator);

        // 分母部分：不能再有符号、不能再有第二个 '/'（digit_check 会拒绝 '/' 和 '+'）
        std::int64_t denominator = parse_digits(rest.substr(slash + 1), radix, int_max);
        if (denominator == 0) throw SchemeException::Invalid_Token("zero denominator: " + token);

        // 约分到最简：6/8 -> 3/4，-6/4 -> -3/2；分母为 1 时退化为整数（4/2 -> 2）。
        const std::int64_t divisor = std::gcd(numerator < 0 ? -numerator : numerator, denominator);
        numerator /= divisor;
        denominator /= divisor;
        if (denominator == 1) return static_cast<int>(numerator);
        return std::make_pair(static_cast<int>(numerator), static_cast<int>(denominator));
    }
}

namespace Reader {
    using namespace Datum_Utility::Helper;

    CharStream::CharStream(std::istream& input) : in_(input) {}

    int CharStream::peek() const { return in_.peek(); }

    int CharStream::get()
    {
        const int character = in_.get();
        if (character == '\n') ++line_;
        return character;
    }

    namespace {
        constexpr int eof = std::char_traits<char>::eof();

        [[noreturn]] void fail(const CharStream& stream, const std::string& message)
        {
            throw SchemeException::Reading_Error("line " + std::to_string(stream.line()) + ": " + message);
        }

        bool at_delimiter(const CharStream& stream)
        {
            const int ch = stream.peek();
            return ch == eof || Lexer::CharSets::is_delimiter(static_cast<char>(ch));
        }

        // 跳过空白和 ; 行注释（注释可以一直到 EOF，不一定有换行）。
        void skip_trivia(CharStream& stream)
        {
            for (;;) {
                const int ch = stream.peek();
                if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v') {
                    stream.get();
                } else if (ch == ';') {
                    while (stream.peek() != eof && stream.get() != '\n') {}
                } else {
                    return;
                }
            }
        }

        // 读一个"普通 token"：一直吃到 delimiter 或 EOF 为止，delimiter 本身留在流里。
        std::string take_token(CharStream& stream)
        {
            std::string token;
            while (!at_delimiter(stream)) token += static_cast<char>(stream.get());
            return token;
        }

        Datum parse_atom(const CharStream& stream, const std::string& token)
        {
            // 布尔必须恰好是 #t / #f：#T、#tbad 都会落到最后的报错。
            if (token == "#t" || token == "#f") return make_boolean(token == "#t");
            try {
                if (auto number = Lexer::validNumber(token)) {
                    if (const int* integer = std::get_if<int>(&*number)) return make_integer(*integer);
                    const auto [numerator, denominator] = std::get<std::pair<int, int>>(*number);
                    return make_rational(numerator, denominator);
                }
            } catch (const SchemeException::Reader_Error& error) {
                fail(stream, error.what());
            }
            if (Lexer::validSymbol(token)) return make_symbol(token);
            fail(stream, "invalid token '" + token + "'");
        }

        // "..." 内部：只认 \n \t \\ \" 四种转义；未闭合或转义后 EOF 都报错。
        Datum read_string(CharStream& stream)
        {
            stream.get();  // 吃掉开头的 "
            std::string text;
            for (;;) {
                const int ch = stream.get();
                if (ch == eof) fail(stream, "unterminated string");
                if (ch == '"') return make_string(std::move(text));
                if (ch != '\\') {
                    text += static_cast<char>(ch);
                    continue;
                }
                const int escaped = stream.get();
                switch (escaped) {
                    case 'n': text += '\n'; break;
                    case 't': text += '\t'; break;
                    case '\\': text += '\\'; break;
                    case '"': text += '"'; break;
                    case eof: fail(stream, "unterminated string escape");
                    default: fail(stream, std::string("invalid string escape \\") + static_cast<char>(escaped));
                }
            }
        }

        // #\a：调用时 '#' 和 '\' 都已被吃掉。之后恰好一个字符，再之后必须是 delimiter（#\ab 非法）。
        Datum finish_character(CharStream& stream)
        {
            const int ch = stream.get();
            if (ch == eof) fail(stream, "#\\ must be followed by a character");
            if (!at_delimiter(stream)) fail(stream, "character literal is longer than one character");
            return make_character(static_cast<char>(ch));
        }

        Datum read_list(CharStream& stream);
    }

    Datum read_datum(CharStream& stream)
    {
        skip_trivia(stream);
        const int ch = stream.peek();
        if (ch == eof) fail(stream, "unexpected end of input, expected a datum");
        if (ch == ')') {
            stream.get();  // 吃掉多余的 ')'，让 REPL 恢复时不会在同一个字符上死循环
            fail(stream, "unexpected ')'");
        }
        if (ch == '(') {
            stream.get();
            return read_list(stream);
        }
        if (ch == '\'') {
            stream.get();
            // 'x 只是 (quote x) 的缩写：读后面"一整个" datum，再套一层 quote。
            Datum quoted = read_datum(stream);
            return list_from({make_symbol("quote"), std::move(quoted)});
        }
        if (ch == '"') return read_string(stream);
        if (ch == '#') {
            // peek 只能看一个字符：要区分 #\x 和 #t / #x1f，必须先吃掉 '#' 再看第二个字符。
            // 吃掉的 '#' 记在 token 里，不是字符字面量时再拼回去。
            std::string token(1, static_cast<char>(stream.get()));
            if (stream.peek() == '\\') {
                stream.get();
                return finish_character(stream);  // 注意 #\( 、#\; 这种"分隔符字符"也合法
            }
            token += take_token(stream);
            return parse_atom(stream, token);
        }
        return parse_atom(stream, take_token(stream));
    }

    namespace {
        // 进入时 '(' 已被吃掉。循环读元素，直到遇到自己的 ')'。
        // 元素先暂存在 vector 里，最后从右往左包成 Pair 链（list_from）。
        Datum read_list(CharStream& stream)
        {
            std::vector<Datum> elements;
            for (;;) {
                skip_trivia(stream);
                const int ch = stream.peek();
                if (ch == eof) fail(stream, "unexpected end of input inside a list, missing ')'");
                if (ch == ')') {
                    stream.get();
                    return list_from(elements);
                }
                if (ch == '.') {
                    std::string token = take_token(stream);
                    if (token != ".") {  // "..." 或 ".abc"：不是 dotted tail，按普通 token 处理
                        elements.push_back(parse_atom(stream, token));
                        continue;
                    }
                    // 独立的 '.'：前面至少一个元素，后面恰好一个 datum，然后必须是 ')'
                    if (elements.empty()) fail(stream, "'.' must follow at least one list element");
                    Datum tail = read_datum(stream);
                    skip_trivia(stream);
                    if (stream.peek() != ')') fail(stream, "exactly one datum must follow '.' before ')'");
                    stream.get();
                    return list_from(elements, std::move(tail));
                }
                elements.push_back(read_datum(stream));  // 遇到 '(' 时这里自然递归读内层
            }
        }
    }
}
