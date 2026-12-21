#include "Reader.h"
#include "Exception.h"

#include <algorithm>
#include <charconv>
#include <string_view>

namespace Lexer {
    bool CharSets::is_digit(char ch)
    {
        return ch >= '0' && ch <= '9';
    }

    bool CharSets::is_hex_digit(char ch)
    {
        return is_digit(ch) || (ch >= 'a' && ch <= 'f') ||
               (ch >= 'A' && ch <= 'F');
    }

    bool CharSets::is_initial(char ch)
    {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               std::string_view("!$%&*/:<=>?^_~").find(ch) != std::string_view::npos;
    }

    bool CharSets::is_special_subsequent(char ch)
    {
        return std::string_view("+-.@").find(ch) != std::string_view::npos;
    }

    bool CharSets::is_peculiar_identifier(char ch)
    {
        return ch == '+' || ch == '-';
    }

    namespace {
        bool is_space(int ch)
        {
            return ch == ' ' || ch == '\t' || ch == '\n' ||
                   ch == '\r' || ch == '\f' || ch == '\v';
        }
    }

    bool CharSets::is_delimiter(char ch)
    {
        return is_space(ch) ||
               std::string_view("()\";'").find(ch) != std::string_view::npos;
    }

    bool validSymbol(const std::string& token)
    {
        if (token.empty()) return false;
        if (token == "..." ||
            (token.size() == 1 && CharSets::is_peculiar_identifier(token.front())))
            return true;
        if (!CharSets::is_initial(token.front())) return false;
        return std::all_of(token.begin() + 1, token.end(), [](char ch) {
            return CharSets::is_initial(ch) || CharSets::is_digit(ch) ||
                   CharSets::is_special_subsequent(ch);
        });
    }

    [[maybe_unused]] bool digit_check(size_t radix, char ch)
    {
        if (CharSets::is_digit(ch)) return static_cast<size_t>(ch - '0') < radix;
        if (ch >= 'a' && ch <= 'f') return static_cast<size_t>(ch - 'a' + 10) < radix;
        if (ch >= 'A' && ch <= 'F') return static_cast<size_t>(ch - 'A' + 10) < radix;
        return false;
    }

    std::optional<std::variant<int, std::pair<int, int>>>
    validNumber(const std::string& token)
    {
        // 今天只读十进制整数。先找到第一位数字，避免把单独的 + 或 - 当成数。
        if (token.empty()) return std::nullopt;
        const auto first_digit = (token.front() == '+' || token.front() == '-') ? 1u : 0u;
        if (first_digit == token.size() || !CharSets::is_digit(token[first_digit]))
            return std::nullopt;

        // from_chars 不认正号；只跳过 +，保留 -，这样 INT_MIN 也能直接读入。
        const char* first = token.data() + (token.front() == '+' ? 1 : 0);
        const char* last = token.data() + token.size();
        int value = 0;
        const auto [end, error] = std::from_chars(first, last, value);
        // 要读完整个 token：12abc 不能偷偷变成 12，溢出也不能硬算。
        if (error != std::errc{} || end != last)
            throw SchemeException::Reader_Error("expected an in-range decimal integer");
        return value;
    }
}

namespace Reader {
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

        void skip_trivia(CharStream& stream)
        {
            for (;;) {
                const int ch = stream.peek();
                if (Lexer::is_space(ch)) {
                    stream.get();
                } else if (ch == ';') {
                    while (stream.peek() != eof && stream.get() != '\n') {}
                } else {
                    return;
                }
            }
        }

        Datum pair_of(const Datum& left, const Datum& right)
        {
            return Datum(std::make_shared<PairDatum>(std::make_pair(left, right)));
        }

        std::string take_token(CharStream& stream)
        {
            std::string token;
            for (int ch = stream.peek();
                 ch != eof && !Lexer::CharSets::is_delimiter(static_cast<char>(ch));
                 ch = stream.peek()) {
                token += static_cast<char>(stream.get());
            }
            return token;
        }

        Datum parse_atom(const std::string& token)
        {
            if (token == "#t" || token == "#f")
                return Datum(std::make_shared<BooleanDatum>(token == "#t"));
            if (auto number = Lexer::validNumber(token))
                return Datum(std::make_shared<IntegerDatum>(std::get<int>(*number)));
            if (Lexer::validSymbol(token))
                return Datum(std::make_shared<SymbolDatum>(token));
            throw SchemeException::Reader_Error("invalid or not yet supported token: " + token);
        }

        Datum read_list(CharStream& stream)
        {
            std::vector<Datum> elements;
            Datum result = NilAccessor::nil_datum();
            for (;;) {
                skip_trivia(stream);
                const int ch = stream.peek();
                if (ch == eof) throw SchemeException::Reader_Error("missing ')'");
                if (ch == ')') {
                    stream.get();
                    break;
                }
                if (ch == '.') {
                    const auto token = take_token(stream);
                    // 只有独立的 . 才表示尾部；... 仍是符号。
                    if (token != ".") {
                        elements.push_back(parse_atom(token));
                        continue;
                    }
                    if (elements.empty())
                        throw SchemeException::Reader_Error("a list dot must follow an element");
                    result = read_datum(stream);
                    skip_trivia(stream);
                    if (stream.get() != ')')
                        throw SchemeException::Reader_Error("a dotted tail must be followed by ')'");
                    break;
                }
                // 让 read_datum 处理每个元素；如果又遇到 '('，自然会递归读内层表。
                elements.push_back(read_datum(stream));
            }

            // 从右向左包：普通表以 () 收尾，点对则用用户写的尾部。
            for (auto it = elements.rbegin(); it != elements.rend(); ++it)
                result = pair_of(*it, result);
            return result;
        }
    }

    Datum read_datum(CharStream& stream)
    {
        skip_trivia(stream);
        // peek 只是看；确定走哪条支路以后再 get，以免吃掉下一条表达式的首字。
        const int ch = stream.peek();
        if (ch == eof) throw SchemeException::Reader_Error("expected a datum before EOF");
        if (ch == ')') throw SchemeException::Reader_Error("unexpected ')'");
        if (ch == '(') {
            stream.get();
            return read_list(stream);
        }
        if (ch == '\'') {
            stream.get();
            const Datum quoted = read_datum(stream);
            const Datum quote(std::make_shared<SymbolDatum>("quote"));
            // 'x 只是 (quote x) 的缩写。这里组装数据，不查 x 的值。
            return pair_of(quote, pair_of(quoted, NilAccessor::nil_datum()));
        }
        if (ch == '"') throw SchemeException::Reader_Error("strings are not implemented yet");

        return parse_atom(take_token(stream));
    }
}
