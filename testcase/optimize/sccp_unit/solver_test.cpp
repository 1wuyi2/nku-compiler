#include <middleend/pass/sccp.h>
#include <cassert>
#include <iostream>

using namespace ME;
using namespace ME::SCCP;

namespace
{
    Operand* I(int v) { return getImmeI32Operand(v); }
    Operand* R(size_t v) { return getRegOperand(v); }
    Operand* L(size_t v) { return getLabelOperand(v); }
    Value C(int v) { return Value::fromConstant(I(v)); }
    const Value O = Value::overdefined();
    const Value U = Value::unknown();

    // Both constant and unknown branch conditions; equal or conflicting Phi inputs.
    void diamond(bool constant, bool equal)
    {
        Function f(new FuncDefInst(DataType::I32, "diamond", {{DataType::I32, R(1)}}));
        Block* entry = f.createBlock();
        Block* left = f.createBlock();
        Block* right = f.createBlock();
        Block* join = f.createBlock();
        auto* cmp = new IcmpInst(DataType::I32, ICmpOp::SGT, constant ? I(5) : R(1), I(3), R(2));
        entry->insert(cmp);
        auto* branch = new BrCondInst(R(2), L(1), L(2));
        entry->insert(branch);
        left->insert(new ArithmeticInst(Operator::ADD, DataType::I32, I(3), I(7), R(3)));
        left->insert(new BrUncondInst(L(3)));
        right->insert(new ArithmeticInst(Operator::ADD, DataType::I32, I(equal ? 3 : 13), I(7), R(4)));
        right->insert(new BrUncondInst(L(3)));
        auto* phi = new PhiInst(DataType::I32, R(5));
        phi->addIncoming(R(3), L(1));
        phi->addIncoming(R(4), L(2));
        join->insert(phi);
        join->insert(new ArithmeticInst(Operator::MUL, DataType::I32, R(5), I(2), R(6)));
        join->insert(new RetInst(DataType::I32, R(6)));
        const auto result = analyze(f);
        assert(result.valueOf(1) == O);
        assert(result.valueOf(2) == (constant ? C(1) : O));
        assert(result.isEdgeExecutable(0, 1));
        assert(result.isEdgeExecutable(0, 2) == !constant);
        assert(result.isBlockExecutable(2) == !constant);
        assert(result.valueOf(4) == (constant ? U : C(equal ? 10 : 20)));
        assert(result.valueOf(5) == (constant || equal ? C(10) : O));
        assert(result.valueOf(6) == (constant || equal ? C(20) : O));
        // The solver must not mutate the original IR.
        assert(entry->insts.back() == branch && branch->cond == R(2));
        assert(phi->incomingVals.size() == 2 && f.blocks.size() == 4);
    }

    // An executable predecessor with a non-executable outgoing edge to the Phi.
    void edgeNotBlock()
    {
        Function f(new FuncDefInst(DataType::I32, "edge", {{DataType::I1, R(1)}}));
        auto* entry = f.createBlock();
        auto* left = f.createBlock();
        auto* right = f.createBlock();
        auto* join = f.createBlock();
        auto* exit = f.createBlock();
        entry->insert(new BrCondInst(R(1), L(1), L(2)));
        left->insert(new BrUncondInst(L(3)));
        right->insert(new BrCondInst(I(0), L(3), L(4)));
        auto* p = new PhiInst(DataType::I32, R(2));
        p->addIncoming(I(10), L(1));
        p->addIncoming(I(99), L(2));
        join->insert(p);
        join->insert(new RetInst(DataType::I32, R(2)));
        exit->insert(new RetInst(DataType::I32, I(0)));
        const auto r = analyze(f);
        assert(r.isBlockExecutable(1) && r.isBlockExecutable(2));
        assert(r.isBlockExecutable(3) && r.isBlockExecutable(4));
        assert(!r.isEdgeExecutable(2, 3));
        assert(r.valueOf(2) == C(10));
    }

    // The first visit sees i=0 and a constant branch; a backedge later changes i.
    void loop()
    {
        Function f(new FuncDefInst(DataType::I32, "loop"));
        auto* entry = f.createBlock();
        auto* header = f.createBlock();
        auto* body = f.createBlock();
        auto* exit = f.createBlock();
        entry->insert(new BrUncondInst(L(1)));
        auto* i = new PhiInst(DataType::I32, R(1));
        i->addIncoming(I(0), L(0));
        i->addIncoming(R(4), L(2));
        auto* invariant = new PhiInst(DataType::I32, R(2));
        invariant->addIncoming(I(7), L(0));
        invariant->addIncoming(R(2), L(2));
        header->insert(i);
        header->insert(invariant);
        header->insert(new IcmpInst(DataType::I32, ICmpOp::SLT, R(1), I(2), R(3)));
        header->insert(new BrCondInst(R(3), L(2), L(3)));
        body->insert(new ArithmeticInst(Operator::ADD, DataType::I32, R(1), I(1), R(4)));
        body->insert(new BrUncondInst(L(1)));
        exit->insert(new RetInst(DataType::I32, R(2)));
        const auto r = analyze(f);
        assert(r.valueOf(1) == O && r.valueOf(3) == O && r.valueOf(4) == O);
        assert(r.valueOf(2) == C(7));
        assert(r.isEdgeExecutable(2, 1));
        assert(r.isEdgeExecutable(1, 2) && r.isEdgeExecutable(1, 3));
    }

    // Undef, memory and calls must not be mistaken for constants.
    void conservative()
    {
        Function f(new FuncDefInst(DataType::I32, "conservative", {{DataType::PTR, R(1)}}));
        auto* entry = f.createBlock();
        auto* yes = f.createBlock();
        auto* no = f.createBlock();
        auto* dead = f.createBlock();
        entry->insert(new LoadInst(DataType::I32, R(1), R(2)));
        entry->insert(new CallInst(DataType::I32, "getint", R(3)));
        entry->insert(new IcmpInst(DataType::I32, ICmpOp::EQ, getUndefOperand(), I(0), R(4)));
        entry->insert(new BrCondInst(R(4), L(1), L(2)));
        yes->insert(new RetInst(DataType::I32, R(2)));
        no->insert(new RetInst(DataType::I32, R(3)));
        dead->insert(new ArithmeticInst(Operator::ADD, DataType::I32, I(1), I(1), R(5)));
        dead->insert(new RetInst(DataType::I32, R(5)));
        const auto r = analyze(f);
        assert(r.valueOf(2) == O && r.valueOf(3) == O && r.valueOf(4) == O);
        assert(r.isEdgeExecutable(0, 1) && r.isEdgeExecutable(0, 2));
        assert(!r.isBlockExecutable(3) && r.valueOf(5) == U);
    }

    void floatsAndWide()
    {
        Function f(new FuncDefInst(DataType::I32, "float_phi", {{DataType::I1, R(1)}}));
        auto* entry = f.createBlock();
        auto* a = f.createBlock();
        auto* b = f.createBlock();
        auto* join = f.createBlock();
        entry->insert(new BrCondInst(R(1), L(1), L(2)));
        a->insert(new BrUncondInst(L(3)));
        b->insert(new BrUncondInst(L(3)));
        auto* p = new PhiInst(DataType::F32, R(2));
        p->addIncoming(getImmeF32Operand(0.0f), L(1));
        p->addIncoming(getImmeF32Operand(-0.0f), L(2));
        join->insert(p);
        auto* wide = new PhiInst(DataType::I64, R(3));
        wide->addIncoming(I(7), L(1));
        wide->addIncoming(I(7), L(2));
        join->insert(wide);
        join->insert(new RetInst(DataType::I32, I(0)));
        const auto r = analyze(f);
        assert(r.valueOf(2) == O && r.valueOf(3) == O);
    }
}

int main()
{
    diamond(true, false);
    diamond(false, false);
    diamond(false, true);
    edgeNotBlock();
    loop();
    conservative();
    floatsAndWide();
    std::cout << "SCCP stage 2: all 7 test scenarios PASS\n";
}
