#include <middleend/pass/sccp_value.h>
#include <cassert>
#include <limits>
#include <iostream>
#include <map>

using namespace ME;
using namespace ME::SCCP;
int main()
{
    auto I = [](int x) { return Value::fromConstant(getImmeI32Operand(x)); };
    auto F = [](float x) { return Value::fromConstant(getImmeF32Operand(x)); };
    const auto U = Value::unknown(), O = Value::overdefined();
    std::map<size_t, Value> regs;
    Lookup lookup = [&](Operand* op) { return regs[op->getRegNum()]; };
    assert(merge(U,I(5)) == I(5));
    assert(merge(I(5),I(5)) == I(5));
    assert(merge(I(5),I(8)) == O);
    assert(merge(O,U) == O);
    assert(merge(F(0.0f),F(-0.0f)) == O);
    assert(readOperand(getUndefOperand(), lookup) == O);
    auto* r = getRegOperand(10);
    auto* dest = getRegOperand(11);
    auto ar = [&](Operator op, DataType type, Operand* a, Operand* b) {
        ArithmeticInst inst(op,type,a,b,dest);
        return evaluate(inst,lookup);
    };
    assert(ar(Operator::ADD,DataType::I32,getImmeI32Operand(2),getImmeI32Operand(3)) == I(5));
    assert(ar(Operator::ADD,DataType::I32,r,getImmeI32Operand(3)) == U);
    regs[10] = I(7);
    assert(ar(Operator::ADD,DataType::I32,r,getImmeI32Operand(3)) == I(10));
    regs[10] = O;
    assert(ar(Operator::ADD,DataType::I32,r,getImmeI32Operand(3)) == O);
    assert(ar(Operator::ADD,DataType::I32,getImmeI32Operand(std::numeric_limits<int>::max()),getImmeI32Operand(1)) == I(std::numeric_limits<int>::min()));
    assert(ar(Operator::DIV,DataType::I32,getImmeI32Operand(-7),getImmeI32Operand(3)) == I(-2));
    assert(ar(Operator::MOD,DataType::I32,getImmeI32Operand(-7),getImmeI32Operand(3)) == I(-1));
    assert(ar(Operator::DIV,DataType::I32,getImmeI32Operand(1),getImmeI32Operand(0)) == O);
    assert(ar(Operator::DIV,DataType::I32,getImmeI32Operand(std::numeric_limits<int>::min()),getImmeI32Operand(-1)) == O);
    assert(ar(Operator::ASHR,DataType::I32,getImmeI32Operand(-8),getImmeI32Operand(2)) == I(-2));
    assert(ar(Operator::SHL,DataType::I32,getImmeI32Operand(1),getImmeI32Operand(32)) == O);
    assert(ar(Operator::ADD,DataType::I64,getImmeI32Operand(1),getImmeI32Operand(2)) == O);
    assert(ar(Operator::FDIV,DataType::F32,getImmeF32Operand(3.0f),getImmeF32Operand(2.0f)) == F(1.5f));
    IcmpInst ic(DataType::I32,ICmpOp::SGT,getImmeI32Operand(8),getImmeI32Operand(5),dest);
    assert(evaluate(ic,lookup) == I(1));
    IcmpInst iu(DataType::I32,ICmpOp::UGT,getImmeI32Operand(-1),getImmeI32Operand(5),dest);
    assert(evaluate(iu,lookup) == I(1));
    FcmpInst fc(DataType::F32,FCmpOp::OLT,getImmeF32Operand(1.5f),getImmeF32Operand(2.0f),dest);
    assert(evaluate(fc,lookup) == I(1));
    SI2FPInst si(getImmeI32Operand(-3),dest);
    assert(evaluate(si,lookup) == F(-3.0f));
    FP2SIInst fp(getImmeF32Operand(-3.9f),dest);
    assert(evaluate(fp,lookup) == I(-3));
    FP2SIInst overflow(getImmeF32Operand(2147483648.0f),dest);
    assert(evaluate(overflow,lookup) == O);
    ZextInst z(DataType::I1,DataType::I32,getImmeI32Operand(1),dest);
    assert(evaluate(z,lookup) == I(1));
    LoadInst ld(DataType::I32,r,dest);
    assert(evaluate(ld,lookup) == O);
    CallInst call(DataType::I32,"getint",dest);
    assert(evaluate(call,lookup) == O);
    std::cout << "SCCP stage 1: all 28 assertions PASS\n";
}
