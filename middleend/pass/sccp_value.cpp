#include <middleend/pass/sccp_value.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace ME::SCCP
{
    namespace
    {
        static_assert(sizeof(int) == sizeof(int32_t));
        uint32_t floatBits(float v)
        {
            uint32_t bits;
            std::memcpy(&bits, &v, sizeof(bits));
            return bits;
        }
        int32_t signedBits(uint32_t bits)
        {
            int32_t value;
            std::memcpy(&value, &bits, sizeof(value));
            return value;
        }
        bool isInt(Operand* op) { return op && op->getType() == OperandType::IMMEI32; }
        bool isFloat(Operand* op) { return op && op->getType() == OperandType::IMMEF32; }
        int32_t intValue(Operand* op) { return static_cast<ImmeI32Operand*>(op)->value; }
        float floatValue(Operand* op) { return static_cast<ImmeF32Operand*>(op)->value; }
        Value integer(int32_t v) { return Value::fromConstant(getImmeI32Operand(v)); }
        Value floating(float v)
        {
            // Conservative: do not materialize non-finite folded results.
            return std::isfinite(v) ? Value::fromConstant(getImmeF32Operand(v)) : Value::overdefined();
        }
        bool supportedInteger(Operator op)
        {
            switch (op)
            {
                case Operator::ADD: case Operator::SUB: case Operator::MUL:
                case Operator::DIV: case Operator::MOD: case Operator::BITAND:
                case Operator::BITXOR: case Operator::SHL: case Operator::ASHR:
                case Operator::LSHR: return true;
                default: return false;
            }
        }
        Value foldInteger(Operator op, int32_t a, int32_t b)
        {
            const uint32_t x = static_cast<uint32_t>(a), y = static_cast<uint32_t>(b);
            switch (op)
            {
                case Operator::ADD: return integer(signedBits(x + y));
                case Operator::SUB: return integer(signedBits(x - y));
                case Operator::MUL: return integer(signedBits(x * y));
                case Operator::BITAND: return integer(signedBits(x & y));
                case Operator::BITXOR: return integer(signedBits(x ^ y));
                case Operator::DIV: case Operator::MOD:
                    if (b == 0 || (a == std::numeric_limits<int32_t>::min() && b == -1))
                        return Value::overdefined();
                    return integer(op == Operator::DIV ? a / b : a % b);
                case Operator::SHL: case Operator::LSHR: case Operator::ASHR:
                    if (b < 0 || b >= 32) return Value::overdefined();
                    if (op == Operator::SHL) return integer(signedBits(x << b));
                    if (op == Operator::LSHR) return integer(signedBits(x >> b));
                    if (b == 0) return integer(a);
                    return integer(signedBits((x >> b) | (a < 0 ? (~uint32_t{0} << (32-b)) : 0u)));
                default: return Value::overdefined();
            }
        }
        Value foldICmp(ICmpOp op, int32_t a, int32_t b, DataType type)
        {
            const uint32_t x = static_cast<uint32_t>(a), y = static_cast<uint32_t>(b);
            // A signed i1 value with bit 1 represents -1.
            const int32_t sa = type == DataType::I1 && a == 1 ? -1 : a;
            const int32_t sb = type == DataType::I1 && b == 1 ? -1 : b;
            switch (op)
            {
                case ICmpOp::EQ: return integer(x == y);
                case ICmpOp::NE: return integer(x != y);
                case ICmpOp::UGT: return integer(x > y);
                case ICmpOp::UGE: return integer(x >= y);
                case ICmpOp::ULT: return integer(x < y);
                case ICmpOp::ULE: return integer(x <= y);
                case ICmpOp::SGT: return integer(sa > sb);
                case ICmpOp::SGE: return integer(sa >= sb);
                case ICmpOp::SLT: return integer(sa < sb);
                case ICmpOp::SLE: return integer(sa <= sb);
                default: return Value::overdefined();
            }
        }
        Value foldFCmp(FCmpOp op, float a, float b)
        {
            const bool u = std::isnan(a) || std::isnan(b);
            switch (op)
            {
                case FCmpOp::OEQ: return integer(!u && a == b);
                case FCmpOp::ONE: return integer(!u && a != b);
                case FCmpOp::OGT: return integer(!u && a > b);
                case FCmpOp::OGE: return integer(!u && a >= b);
                case FCmpOp::OLT: return integer(!u && a < b);
                case FCmpOp::OLE: return integer(!u && a <= b);
                case FCmpOp::ORD: return integer(!u);
                case FCmpOp::UEQ: return integer(u || a == b);
                case FCmpOp::UNE: return integer(u || a != b);
                case FCmpOp::UGT: return integer(u || a > b);
                case FCmpOp::UGE: return integer(u || a >= b);
                case FCmpOp::ULT: return integer(u || a < b);
                case FCmpOp::ULE: return integer(u || a <= b);
                case FCmpOp::UNO: return integer(u);
                default: return Value::overdefined();
            }
        }
        template<typename F>
        Value unary(Operand* src, const Lookup& lookup, F fold)
        {
            Value v = readOperand(src, lookup);
            return v.state == State::CONSTANT ? fold(v.constant) : v;
        }
        template<typename F>
        Value binary(Operand* lhs, Operand* rhs, const Lookup& lookup, F fold)
        {
            Value a = readOperand(lhs, lookup), b = readOperand(rhs, lookup);
            if (a.state == State::OVERDEFINED || b.state == State::OVERDEFINED) return Value::overdefined();
            if (a.state == State::UNKNOWN || b.state == State::UNKNOWN) return Value::unknown();
            return fold(a.constant, b.constant);
        }
    }

    Value Value::unknown() { return {}; }
    Value Value::overdefined() { return {State::OVERDEFINED, nullptr}; }
    Value Value::fromConstant(Operand* op)
    {
        return isInt(op) || isFloat(op) ? Value{State::CONSTANT, op} : overdefined();
    }
    bool Value::operator==(const Value& other) const
    {
        if (state != other.state) return false;
        if (state != State::CONSTANT) return true;
        if (isInt(constant) && isInt(other.constant)) return intValue(constant) == intValue(other.constant);
        if (isFloat(constant) && isFloat(other.constant))
            return floatBits(floatValue(constant)) == floatBits(floatValue(other.constant));
        return false;
    }
    Value merge(const Value& a, const Value& b)
    {
        if (a.state == State::OVERDEFINED || b.state == State::OVERDEFINED) return Value::overdefined();
        if (a.state == State::UNKNOWN) return b;
        if (b.state == State::UNKNOWN) return a;
        return a == b ? a : Value::overdefined();
    }
    Value readOperand(Operand* op, const Lookup& lookup)
    {
        if (!op) return Value::overdefined();
        if (op->getType() == OperandType::REG) return lookup(op);
        // IR undef is not the analysis lattice's UNKNOWN state.
        return Value::fromConstant(op);
    }
    Value evaluate(Instruction& inst, const Lookup& lookup)
    {
        if (auto* a = dynamic_cast<ArithmeticInst*>(&inst))
        {
            if (a->dt == DataType::I32 && supportedInteger(a->opcode))
                return binary(a->lhs, a->rhs, lookup, [&](Operand* l, Operand* r) {
                    return isInt(l) && isInt(r) ? foldInteger(a->opcode, intValue(l), intValue(r)) : Value::overdefined();
                });
            if (a->dt == DataType::I1 && (a->opcode == Operator::BITAND || a->opcode == Operator::BITXOR))
                return binary(a->lhs, a->rhs, lookup, [&](Operand* l, Operand* r) {
                    if (!isInt(l) || !isInt(r) || (intValue(l) != 0 && intValue(l) != 1) ||
                        (intValue(r) != 0 && intValue(r) != 1)) return Value::overdefined();
                    return foldInteger(a->opcode, intValue(l), intValue(r));
                });
            if (a->dt == DataType::F32 && (a->opcode == Operator::FADD || a->opcode == Operator::FSUB ||
                a->opcode == Operator::FMUL || a->opcode == Operator::FDIV))
                return binary(a->lhs, a->rhs, lookup, [&](Operand* l, Operand* r) {
                    if (!isFloat(l) || !isFloat(r)) return Value::overdefined();
                    const float x = floatValue(l), y = floatValue(r);
                    if (!std::isfinite(x) || !std::isfinite(y)) return Value::overdefined();
                    switch (a->opcode)
                    {
                        case Operator::FADD: return floating(x + y);
                        case Operator::FSUB: return floating(x - y);
                        case Operator::FMUL: return floating(x * y);
                        case Operator::FDIV: return y == 0.0f ? Value::overdefined() : floating(x / y);
                        default: return Value::overdefined();
                    }
                });
            return Value::overdefined();
        }
        if (auto* c = dynamic_cast<IcmpInst*>(&inst))
        {
            if (c->dt != DataType::I32 && c->dt != DataType::I1) return Value::overdefined();
            return binary(c->lhs, c->rhs, lookup, [&](Operand* l, Operand* r) {
                if (!isInt(l) || !isInt(r)) return Value::overdefined();
                if (c->dt == DataType::I1 && ((intValue(l) != 0 && intValue(l) != 1) ||
                    (intValue(r) != 0 && intValue(r) != 1))) return Value::overdefined();
                return foldICmp(c->cond, intValue(l), intValue(r), c->dt);
            });
        }
        if (auto* c = dynamic_cast<FcmpInst*>(&inst))
        {
            if (c->dt != DataType::F32) return Value::overdefined();
            return binary(c->lhs, c->rhs, lookup, [&](Operand* l, Operand* r) {
                return isFloat(l) && isFloat(r) ? foldFCmp(c->cond, floatValue(l), floatValue(r)) : Value::overdefined();
            });
        }
        if (auto* c = dynamic_cast<SI2FPInst*>(&inst))
            return unary(c->src, lookup, [](Operand* op) {
                return isInt(op) ? floating(static_cast<float>(intValue(op))) : Value::overdefined();
            });
        if (auto* c = dynamic_cast<FP2SIInst*>(&inst))
            return unary(c->src, lookup, [](Operand* op) {
                if (!isFloat(op)) return Value::overdefined();
                const double v = std::trunc(static_cast<double>(floatValue(op)));
                if (!std::isfinite(v) || v < -2147483648.0 || v >= 2147483648.0) return Value::overdefined();
                return integer(static_cast<int32_t>(v));
            });
        if (auto* c = dynamic_cast<ZextInst*>(&inst))
        {
            if (c->to != DataType::I32 || (c->from != DataType::I1 && c->from != DataType::I8))
                return Value::overdefined();
            return unary(c->src, lookup, [&](Operand* op) {
                if (!isInt(op)) return Value::overdefined();
                const int32_t max = c->from == DataType::I1 ? 1 : 255;
                const int32_t value = intValue(op);
                return value >= 0 && value <= max ? integer(value) : Value::overdefined();
            });
        }
        return Value::overdefined();
    }
}
