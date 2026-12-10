#include <middleend/pass/scalar_expr.h>
#include <transfer.h>
#include <debug.h>
#include <algorithm>

namespace ME::ScalarExpr
{
    namespace
    {
        void hashCombine(size_t& seed, size_t value)
        {
            seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6U) + (seed >> 2U);
        }

        bool isExpressionArithmetic(Operator opcode)
        {
            switch (opcode)
            {
                case Operator::ADD:
                case Operator::SUB:
                case Operator::MUL:
                case Operator::DIV:
                case Operator::MOD:
                case Operator::BITXOR:
                case Operator::BITAND:
                case Operator::SHL:
                case Operator::ASHR:
                case Operator::LSHR:
                case Operator::FADD:
                case Operator::FSUB:
                case Operator::FMUL:
                case Operator::FDIV: return true;
                default: return false;
            }
        }

        bool isIntegerCommutative(Operator opcode)
        {
            return opcode == Operator::ADD || opcode == Operator::MUL || opcode == Operator::BITAND ||
                   opcode == Operator::BITXOR;
        }
    }  // namespace

    bool OperandKey::operator==(const OperandKey& other) const
    {
        return type == other.type && payload == other.payload && text == other.text;
    }

    bool OperandKey::operator<(const OperandKey& other) const
    {
        if (type != other.type) return static_cast<int>(type) < static_cast<int>(other.type);
        if (payload != other.payload) return payload < other.payload;
        return text < other.text;
    }

    size_t OperandKeyHash::operator()(const OperandKey& key) const
    {
        size_t seed = std::hash<int>{}(static_cast<int>(key.type));
        hashCombine(seed, std::hash<uint64_t>{}(key.payload));
        hashCombine(seed, std::hash<std::string>{}(key.text));
        return seed;
    }

    bool ExpressionKey::operator==(const ExpressionKey& other) const
    {
        if (opcode != other.opcode || primaryType != other.primaryType || secondaryType != other.secondaryType ||
            predicate != other.predicate || operandCount != other.operandCount)
            return false;
        for (size_t i = 0; i < operandCount; ++i)
            if (!(operands[i] == other.operands[i])) return false;
        return true;
    }

    size_t ExpressionKeyHash::operator()(const ExpressionKey& key) const
    {
        size_t seed = std::hash<int>{}(static_cast<int>(key.opcode));
        hashCombine(seed, std::hash<int>{}(static_cast<int>(key.primaryType)));
        hashCombine(seed, std::hash<int>{}(static_cast<int>(key.secondaryType)));
        hashCombine(seed, std::hash<int>{}(key.predicate));
        hashCombine(seed, std::hash<size_t>{}(key.operandCount));
        OperandKeyHash operandHash;
        for (size_t i = 0; i < key.operandCount; ++i) hashCombine(seed, operandHash(key.operands[i]));
        return seed;
    }

    std::optional<OperandKey> makeSemanticOperandKey(Operand* operand)
    {
        if (!operand || operand->getType() == OperandType::UNDEF) return std::nullopt;

        OperandKey key;
        key.type = operand->getType();
        switch (key.type)
        {
            case OperandType::REG: key.payload = operand->getRegNum(); break;
            case OperandType::IMMEI32:
                key.payload = static_cast<uint32_t>(static_cast<ImmeI32Operand*>(operand)->value);
                break;
            case OperandType::IMMEF32:
                // 保留精确位型，不能将 +0.0、-0.0 或不同 NaN 表示合并。
                key.payload = static_cast<uint32_t>(FLOAT_TO_INT_BITS(static_cast<ImmeF32Operand*>(operand)->value));
                break;
            case OperandType::GLOBAL: key.text = static_cast<GlobalOperand*>(operand)->name; break;
            case OperandType::LABEL: key.payload = static_cast<LabelOperand*>(operand)->lnum; break;
            case OperandType::UNKNOWN:
            case OperandType::IMMEI64: key.text = operand->toString(); break;
            case OperandType::UNDEF: return std::nullopt;
        }
        return key;
    }

    std::optional<ExpressionKey> makeExpressionKey(Instruction& inst, const OperandKeyBuilder& operandKeyBuilder)
    {
        ExpressionKey key;
        Operand*      sources[2] = {nullptr, nullptr};

        if (auto* arithmetic = dynamic_cast<ArithmeticInst*>(&inst))
        {
            if (!isExpressionArithmetic(arithmetic->opcode)) return std::nullopt;
            key.opcode       = arithmetic->opcode;
            key.primaryType  = arithmetic->dt;
            key.operandCount = 2;
            sources[0]       = arithmetic->lhs;
            sources[1]       = arithmetic->rhs;
        }
        else if (auto* compare = dynamic_cast<IcmpInst*>(&inst))
        {
            key.opcode       = Operator::ICMP;
            key.primaryType  = compare->dt;
            key.predicate    = static_cast<int>(compare->cond);
            key.operandCount = 2;
            sources[0]       = compare->lhs;
            sources[1]       = compare->rhs;
        }
        else if (auto* compare = dynamic_cast<FcmpInst*>(&inst))
        {
            key.opcode       = Operator::FCMP;
            key.primaryType  = compare->dt;
            key.predicate    = static_cast<int>(compare->cond);
            key.operandCount = 2;
            sources[0]       = compare->lhs;
            sources[1]       = compare->rhs;
        }
        else if (auto* convert = dynamic_cast<SI2FPInst*>(&inst))
        {
            key.opcode        = Operator::SITOFP;
            key.primaryType   = DataType::I32;
            key.secondaryType = DataType::F32;
            key.operandCount  = 1;
            sources[0]        = convert->src;
        }
        else if (auto* convert = dynamic_cast<FP2SIInst*>(&inst))
        {
            key.opcode        = Operator::FPTOSI;
            key.primaryType   = DataType::F32;
            key.secondaryType = DataType::I32;
            key.operandCount  = 1;
            sources[0]        = convert->src;
        }
        else if (auto* convert = dynamic_cast<ZextInst*>(&inst))
        {
            key.opcode        = Operator::ZEXT;
            key.primaryType   = convert->from;
            key.secondaryType = convert->to;
            key.operandCount  = 1;
            sources[0]        = convert->src;
        }
        else
            return std::nullopt;

        for (size_t i = 0; i < key.operandCount; ++i)
        {
            std::optional<OperandKey> operandKey = operandKeyBuilder(sources[i]);
            if (!operandKey) return std::nullopt;
            key.operands[i] = *operandKey;
        }

        // 浮点运算不重排，避免在没有 fast-math 保证时改变其语义。
        const bool commutativeCompare =
            key.opcode == Operator::ICMP &&
            (key.predicate == static_cast<int>(ICmpOp::EQ) || key.predicate == static_cast<int>(ICmpOp::NE));
        if (key.operandCount == 2 && (isIntegerCommutative(key.opcode) || commutativeCompare) &&
            key.operands[1] < key.operands[0])
            std::swap(key.operands[0], key.operands[1]);
        return key;
    }

    bool isScalarExpression(Instruction& inst) { return makeExpressionKey(inst, makeSemanticOperandKey).has_value(); }

    bool isSafelyMovableScalar(Instruction& inst)
    {
        // 含 undef 或不属于共享表达式白名单的指令不参与移动。
        if (!makeExpressionKey(inst, makeSemanticOperandKey)) return false;
        if (auto* arithmetic = dynamic_cast<ArithmeticInst*>(&inst))
        {
            switch (arithmetic->opcode)
            {
                case Operator::ADD:
                case Operator::SUB:
                case Operator::MUL:
                case Operator::BITXOR:
                case Operator::BITAND:
                case Operator::SHL:
                case Operator::ASHR:
                case Operator::LSHR:
                case Operator::FADD:
                case Operator::FSUB:
                case Operator::FMUL: return true;
                // 除法、取模及浮点除法保守地不进行推测移动。
                default: return false;
            }
        }
        return dynamic_cast<IcmpInst*>(&inst) || dynamic_cast<FcmpInst*>(&inst) || dynamic_cast<SI2FPInst*>(&inst) ||
               dynamic_cast<ZextInst*>(&inst);
    }
}  // namespace ME::ScalarExpr
