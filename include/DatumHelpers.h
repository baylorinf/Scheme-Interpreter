// DatumHelpers.h —— 创建 / 检查 Datum 的小工具（Stage 1b 引入，之后各阶段共用）
//
// 为什么要有它：
//   官方 Datum.h 只给了类型和构造函数，直接写
//       Datum(std::make_shared<PairDatum>(std::make_pair(a, b)))
//   既啰嗦又容易写错。把"造一个整数 / 造一个 Pair / 判断是不是某个符号"
//   这类重复动作收拢到这里，Reader、Analyzer、Evaluator、Expander 都能复用，
//   Code Review 时也能说清楚"类型转换只在一个地方发生"。
//
// 约定：
//   * 所有函数都是 inline，放在头文件里即可，不需要改 CMake。
//   * as<T>() 使用 static_pointer_cast，调用前**必须**先用 is()/getType() 确认类型
//     （Datum_Type 这个 tag 保证了转换正确，见 README 的 C++ hints）。
#ifndef SCHEME_PRO_DATUM_HELPERS_H
#define SCHEME_PRO_DATUM_HELPERS_H

#include "Datum.h"

#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Datum_Utility::Helper {

    // ---------- 构造 ----------
    inline Datum make_boolean(bool value) { return Datum(std::make_shared<BooleanDatum>(value)); }
    inline Datum make_integer(int value) { return Datum(std::make_shared<IntegerDatum>(value)); }
    // 调用者保证 (numerator, denominator) 已经约分、分母 > 1。
    inline Datum make_rational(int numerator, int denominator)
    {
        return Datum(std::make_shared<RationalNumberDatum>(std::make_pair(numerator, denominator)));
    }
    inline Datum make_character(char value) { return Datum(std::make_shared<CharacterDatum>(value)); }
    inline Datum make_string(std::string value) { return Datum(std::make_shared<StringDatum>(std::move(value))); }
    inline Datum make_symbol(std::string name) { return Datum(std::make_shared<SymbolDatum>(std::move(name))); }
    inline Datum make_void() { return Datum(std::make_shared<VoidDatum>()); }
    // 空表是全局唯一的单例（见 Datum.h 的 NilAccessor），所以返回引用即可。
    inline const Datum& nil() { return NilAccessor::nil_datum(); }
    inline Datum cons(Datum car, Datum cdr)
    {
        return Datum(std::make_shared<PairDatum>(std::make_pair(std::move(car), std::move(cdr))));
    }

    // ---------- 检查与取值 ----------
    inline bool is(const Datum& datum, Datum_Type type) { return datum.getType() == type; }
    inline bool is_nil(const Datum& datum) { return is(datum, Datum_Type::D_NIL); }
    inline bool is_pair(const Datum& datum) { return is(datum, Datum_Type::D_Pair); }
    inline bool is_symbol(const Datum& datum) { return is(datum, Datum_Type::D_Symbol); }
    inline bool is_number(const Datum& datum)
    {
        return is(datum, Datum_Type::D_Integer) || is(datum, Datum_Type::D_Rational);
    }

    template <typename T>
    std::shared_ptr<T> as(const Datum& datum) { return std::static_pointer_cast<T>(datum.base); }

    inline const std::string& symbol_name(const Datum& datum) { return as<SymbolDatum>(datum)->value; }
    // 判断 datum 是否是名为 name 的符号，例如 is_symbol_named(head, "quote")。
    inline bool is_symbol_named(const Datum& datum, std::string_view name)
    {
        return is_symbol(datum) && symbol_name(datum) == name;
    }
    inline const Datum& car(const Datum& pair) { return as<PairDatum>(pair)->value.first; }
    inline const Datum& cdr(const Datum& pair) { return as<PairDatum>(pair)->value.second; }

    // ---------- list <-> vector ----------
    // 把 items 从右往左包成 (items... . tail)；tail 默认是空表，即 proper list。
    inline Datum list_from(const std::vector<Datum>& items, Datum tail = nil())
    {
        Datum result = std::move(tail);
        for (auto it = items.rbegin(); it != items.rend(); ++it) result = cons(*it, result);
        return result;
    }

    // 把 proper list 拆成 vector；遇到 improper list（如 (a . b)）返回 nullopt。
    // Analyzer 依赖它统一拒绝 (if #t 1 . 2) 这类"带点"的特殊形式。
    inline std::optional<std::vector<Datum>> list_to_vector(const Datum& list)
    {
        std::vector<Datum> items;
        Datum current = list;
        while (is_pair(current)) {
            items.push_back(car(current));
            current = cdr(current);
        }
        if (!is_nil(current)) return std::nullopt;
        return items;
    }

    // 把任意 Datum 打印成字符串，专门用来拼错误信息。
    inline std::string to_string(const Datum& datum)
    {
        if (!datum.base) return "<unassigned>";
        std::ostringstream out;
        datum.base->write(out);
        return out.str();
    }
}

#endif
