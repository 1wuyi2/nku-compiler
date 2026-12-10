#ifndef __MIDDLEEND_PASS_SCALAR_EXPR_H__
#define __MIDDLEEND_PASS_SCALAR_EXPR_H__

#include <middleend/module/ir_instruction.h>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace ME::ScalarExpr
{
    struct OperandKey
    {
        OperandType type    = OperandType::UNKNOWN;
        uint64_t    payload = 0;
        std::string text;

        bool operator==(const OperandKey& other) const;
        bool operator<(const OperandKey& other) const;
    };

    struct OperandKeyHash
    {
        size_t operator()(const OperandKey& key) const;
    };

    struct ExpressionKey
    {
        Operator                  opcode        = Operator::OTHER;
        DataType                  primaryType   = DataType::UNK;
        DataType                  secondaryType = DataType::UNK;
        int                       predicate     = 0;
        size_t                    operandCount  = 0;
        std::array<OperandKey, 2> operands{};

        bool operator==(const ExpressionKey& other) const;
    };

    struct ExpressionKeyHash
    {
        size_t operator()(const ExpressionKey& key) const;
    };

    using OperandKeyBuilder = std::function<std::optional<OperandKey>(Operand*)>;

    // 使用 Operand 的真实 IR 语义构造键；寄存器以编号区分，浮点立即数以原始位型区分。
    std::optional<OperandKey> makeSemanticOperandKey(Operand* operand);

    // 仅为明确白名单中的无副作用标量表达式构造键。
    std::optional<ExpressionKey> makeExpressionKey(Instruction& inst, const OperandKeyBuilder& operandKeyBuilder);

    bool isScalarExpression(Instruction& inst);
    bool isSafelyMovableScalar(Instruction& inst);
}  // namespace ME::ScalarExpr

#endif  // __MIDDLEEND_PASS_SCALAR_EXPR_H__
