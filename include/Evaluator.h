#ifndef SCHEME_PRO_EVALUATOR_H
#define SCHEME_PRO_EVALUATOR_H

#include "Datum.h"
#include "Frame.h"
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace AST {
    class ASTNode;
    class ASTNodeBase;
}

namespace Evaluator {
    using namespace Datum_Utility;
    using namespace Frame;
    using namespace AST;
    struct TailCall {
        Datum procedure;
        std::vector<Datum> arguments;
        std::shared_ptr<Env> environment;
    };

    class EvalResult {
    public:
        std::variant<Datum, TailCall> result;

        EvalResult(Datum);
        EvalResult(TailCall);
        static EvalResult tail_call(Datum, std::vector<Datum>,
                                    std::shared_ptr<Env>);
    };

    class ProcedureDatum : public DatumBase {
    public:
        explicit ProcedureDatum(Datum_Type);
        void write(std::ostream&) const override;
        virtual EvalResult apply(const std::vector<Datum>&, Env&) const = 0;
    };

    class PrimitiveProcedure : public ProcedureDatum {
        std::string name;
        std::function<Datum(const std::vector<Datum>&)> function;
    public:
        PrimitiveProcedure(std::string, std::function<Datum(const std::vector<Datum>&)>);
        EvalResult apply(const std::vector<Datum>&, Env&) const override;
    };

    class ClosureProcedure : public ProcedureDatum {
        std::vector<std::string> parameters;
        std::optional<std::string> rest_parameter;
        std::vector<ASTNode> body;
        std::shared_ptr<Env> captured_environment;
    public:
        ClosureProcedure(std::vector<std::string>, std::optional<std::string>,
            std::vector<ASTNode>, std::shared_ptr<Env>);
        EvalResult apply(const std::vector<Datum>&, Env&) const override;
        const std::shared_ptr<Env>& environment() const { return captured_environment; }
    };

    Datum evaluate(const ASTNodeBase&, Env&, bool tail_position = false);
    Datum apply(const Datum&, const std::vector<Datum>&, Env&);
    std::shared_ptr<Env> make_global_environment(CompileEnv&);
}

#endif
