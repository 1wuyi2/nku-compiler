#ifndef __MIDDLEEND_PASS_SCCP_VALUE_H__
#define __MIDDLEEND_PASS_SCCP_VALUE_H__

#include <middleend/module/ir_instruction.h>
#include <functional>

namespace ME::SCCP
{
    enum class State { UNKNOWN, CONSTANT, OVERDEFINED };

    struct Value
    {
        State state = State::UNKNOWN;
        Operand* constant = nullptr;

        static Value unknown();
        static Value overdefined();
        static Value fromConstant(Operand* operand);
        bool operator==(const Value& other) const;
    };

    using Lookup = std::function<Value(Operand*)>;
    Value merge(const Value& lhs, const Value& rhs);
    Value readOperand(Operand* operand, const Lookup& lookup);
    // Phi and branches are handled by the solver, not by this evaluator.
    Value evaluate(Instruction& inst, const Lookup& lookup);
}
#endif
