#include <middleend/pass/sccp_transform.h>
#include <middleend/pass/analysis/cfg.h>
#include <middleend/pass/ir_utils.h>
#include <cassert>
#include <iostream>
#include <set>

using namespace ME;
namespace
{
    Operand* I(int v) { return getImmeI32Operand(v); }
    Operand* R(size_t v) { return getRegOperand(v); }
    Operand* L(size_t v) { return getLabelOperand(v); }
    void run(Function& f)
    {
        SCCPPass pass;
        pass.runOnFunction(f);
        Analysis::CFG cfg;
        cfg.build(f);
        const auto defs = IRUtils::buildDefMap(f);
        std::set<size_t> args;
        for (auto& a : f.funcDef->argRegs) args.insert(a.second->getRegNum());
        for (auto& [id, b] : f.blocks)
        {
            assert(!b->insts.empty() && b->insts.back()->isTerminator());
            const std::set<size_t> preds(cfg.invG_id[id].begin(), cfg.invG_id[id].end());
            for (auto* inst : b->insts)
            {
                if (auto* phi = dynamic_cast<PhiInst*>(inst))
                {
                    std::set<size_t> incoming;
                    for (auto& pair : phi->incomingVals)
                        incoming.insert(static_cast<LabelOperand*>(pair.first)->lnum);
                    assert(incoming == preds);
                }
                IRUtils::forEachSourceOperand(*inst, [&](Operand*& op) {
                    if (op && op->getType() == OperandType::REG)
                        assert(defs.count(op->getRegNum()) || args.count(op->getRegNum()));
                });
            }
        }
        Analysis::AM.invalidate(f);
    }
    void constantDiamond()
    {
        Function f(new FuncDefInst(DataType::I32, "diamond"));
        auto* entry=f.createBlock(); auto* left=f.createBlock(); auto* right=f.createBlock(); auto* join=f.createBlock();
        entry->insert(new IcmpInst(DataType::I32,ICmpOp::SGT,I(5),I(3),R(1)));
        entry->insert(new BrCondInst(R(1),L(1),L(2)));
        left->insert(new ArithmeticInst(Operator::DIV,DataType::I32,I(20),I(2),R(2)));
        left->insert(new BrUncondInst(L(3)));
        right->insert(new CallInst(DataType::I32,"getint",R(3)));
        right->insert(new BrUncondInst(L(3)));
        auto* phi=new PhiInst(DataType::I32,R(4)); phi->addIncoming(R(2),L(1)); phi->addIncoming(R(3),L(2));
        join->insert(phi); join->insert(new RetInst(DataType::I32,R(4)));
        run(f);
        assert(f.blocks.size()==3 && !f.getBlock(2));
        assert(entry->insts.size()==1 && dynamic_cast<BrUncondInst*>(entry->insts.back()));
        assert(left->insts.size()==1 && join->insts.size()==1);
        assert(static_cast<RetInst*>(join->insts.back())->res==I(10));
        run(f); // Repeatability.
    }
    void survivingPredecessor()
    {
        Function f(new FuncDefInst(DataType::I32,"edges",{{DataType::I1,R(1)},{DataType::I32,R(2)}}));
        auto* entry=f.createBlock(); auto* left=f.createBlock(); auto* right=f.createBlock(); auto* alt=f.createBlock(); auto* join=f.createBlock();
        entry->insert(new BrCondInst(R(1),L(1),L(2)));
        left->insert(new BrUncondInst(L(4)));
        right->insert(new BrCondInst(I(0),L(4),L(3)));
        alt->insert(new BrUncondInst(L(4)));
        auto* phi=new PhiInst(DataType::I32,R(3));
        phi->addIncoming(R(2),L(1)); phi->addIncoming(I(99),L(2)); phi->addIncoming(I(20),L(3));
        join->insert(phi); join->insert(new RetInst(DataType::I32,R(3)));
        run(f);
        assert(f.blocks.size()==5 && phi->incomingVals.size()==2 && !phi->incomingVals.count(L(2)));
        assert(phi->incomingVals.at(L(1))==R(2) && phi->incomingVals.at(L(3))==I(20));
    }
    void effectsAndInvalidDivision()
    {
        Function f(new FuncDefInst(DataType::I32,"effects",{{DataType::PTR,R(1)}}));
        auto* b=f.createBlock();
        auto* load=new LoadInst(DataType::I32,R(1),R(2)); b->insert(load);
        auto* call=new CallInst(DataType::I32,"getint",R(3)); b->insert(call);
        auto* div=new ArithmeticInst(Operator::DIV,DataType::I32,R(2),I(0),R(4)); b->insert(div);
        auto* store=new StoreInst(DataType::I32,R(3),R(1)); b->insert(store);
        b->insert(new ArithmeticInst(Operator::ADD,DataType::I32,I(4),I(5),R(5)));
        b->insert(new RetInst(DataType::I32,R(5)));
        run(f);
        assert(b->insts.size()==5 && b->insts[0]==load && b->insts[1]==call && b->insts[2]==div && b->insts[3]==store);
        assert(static_cast<RetInst*>(b->insts.back())->res==I(9));
    }
    void loop()
    {
        Function f(new FuncDefInst(DataType::I32,"loop"));
        auto* entry=f.createBlock(); auto* head=f.createBlock(); auto* body=f.createBlock(); auto* exit=f.createBlock();
        entry->insert(new BrUncondInst(L(1)));
        auto* i=new PhiInst(DataType::I32,R(1)); i->addIncoming(I(0),L(0)); i->addIncoming(R(4),L(2));
        auto* c=new PhiInst(DataType::I32,R(2)); c->addIncoming(I(7),L(0)); c->addIncoming(R(2),L(2));
        head->insert(i); head->insert(c);
        head->insert(new IcmpInst(DataType::I32,ICmpOp::SLT,R(1),I(2),R(3)));
        head->insert(new BrCondInst(R(3),L(2),L(3)));
        body->insert(new ArithmeticInst(Operator::ADD,DataType::I32,R(1),I(1),R(4)));
        body->insert(new BrUncondInst(L(1)));
        exit->insert(new RetInst(DataType::I32,R(2)));
        run(f);
        assert(f.blocks.size()==4 && head->insts.front()==i && head->insts.size()==3);
        assert(dynamic_cast<BrCondInst*>(head->insts.back()));
        assert(static_cast<RetInst*>(exit->insts.back())->res==I(7));
    }
    void identicalTargets()
    {
        Function f(new FuncDefInst(DataType::I32,"same",{{DataType::I32,R(1)}}));
        auto* entry=f.createBlock(); auto* join=f.createBlock();
        entry->insert(new BrCondInst(I(1),L(1),L(1)));
        auto* phi=new PhiInst(DataType::I32,R(2)); phi->addIncoming(R(1),L(0));
        join->insert(phi); join->insert(new RetInst(DataType::I32,R(2)));
        run(f);
        assert(dynamic_cast<BrUncondInst*>(entry->insts.back()) && phi->incomingVals.size()==1);
    }
    void floatAndWide()
    {
        Function f(new FuncDefInst(DataType::I32,"floatwide"));
        auto* b=f.createBlock();
        b->insert(new SI2FPInst(I(3),R(1)));
        b->insert(new ArithmeticInst(Operator::FMUL,DataType::F32,R(1),getImmeF32Operand(2.5f),R(2)));
        b->insert(new FP2SIInst(R(2),R(3)));
        auto* wide=new ArithmeticInst(Operator::ADD,DataType::I64,I(1),I(2),R(4)); b->insert(wide);
        b->insert(new CallInst(DataType::VOID,"sink",{{DataType::I64,R(4)}}));
        b->insert(new RetInst(DataType::I32,R(3)));
        run(f);
        assert(b->insts.size()==3 && b->insts.front()==wide);
        assert(static_cast<RetInst*>(b->insts.back())->res==I(7));
    }
}
int main()
{
    constantDiamond(); survivingPredecessor(); effectsAndInvalidDivision(); loop(); identicalTargets(); floatAndWide();
    std::cout << "SCCP stage 3: all 6 test scenarios PASS\n";
}
