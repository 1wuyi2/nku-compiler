#include <middleend/pass/tco_transform.h>
#include <middleend/pass/analysis/cfg.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/ir_utils.h>
#include <cassert>
#include <iostream>
#include <set>

using namespace ME;
namespace
{
    Operand* R(size_t r) { return getRegOperand(r); }
    Operand* I(int n) { return getImmeI32Operand(n); }
    Operand* L(Block* b) { return getLabelOperand(b->blockId); }
    size_t calls(Function& f)
    {
        size_t n = 0;
        for (auto& [id,b] : f.blocks)
            for (auto* inst : b->insts)
                if (auto* c = dynamic_cast<CallInst*>(inst); c && c->funcName == f.funcDef->funcName) ++n;
        return n;
    }
    void verify(Function& f)
    {
        Analysis::CFG cfg; cfg.build(f);
        const auto defs = IRUtils::buildDefMap(f);
        std::set<size_t> args;
        for (const auto& a : f.funcDef->argRegs) args.insert(a.second->getRegNum());
        assert(cfg.invG_id[f.blocks.begin()->first].empty());
        for (auto& [id,b] : f.blocks)
        {
            assert(!b->insts.empty() && b->insts.back()->isTerminator());
            bool nonPhi = false;
            for (size_t i=0;i<b->insts.size();++i)
            {
                auto* inst=b->insts[i];
                assert(!inst->isTerminator() || i+1==b->insts.size());
                if (auto* p=dynamic_cast<PhiInst*>(inst))
                {
                    assert(!nonPhi);
                    std::set<size_t> incoming;
                    for (auto& [label,value]:p->incomingVals)
                    {
                        assert(label->getType()==OperandType::LABEL && value);
                        incoming.insert(static_cast<LabelOperand*>(label)->lnum);
                    }
                    const auto& pred=cfg.invG_id[id];
                    assert(incoming==std::set<size_t>(pred.begin(),pred.end()));
                }
                else nonPhi=true;
                IRUtils::forEachSourceOperand(*inst,[&](Operand*& op){
                    if(op && op->getType()==OperandType::REG)
                        assert(args.count(op->getRegNum()) || defs.count(op->getRegNum()));
                });
            }
        }
    }
    Block* headerOf(Block* entry,Function& f)
    {
        assert(entry->insts.size()==1);
        auto* br=dynamic_cast<BrUncondInst*>(entry->insts.front()); assert(br);
        return f.getBlock(static_cast<LabelOperand*>(br->target)->lnum);
    }
    void swapArgs()
    {
        Function f(new FuncDefInst(DataType::I32,"f",{{DataType::I32,R(1)},{DataType::I32,R(2)},{DataType::I32,R(3)}}));
        f.setMaxReg(6);
        auto* e=f.createBlock(); auto* stop=f.createBlock(); auto* recur=f.createBlock();
        e->insert(new IcmpInst(DataType::I32,ICmpOp::EQ,R(3),I(0),R(4)));
        e->insert(new BrCondInst(R(4),L(stop),L(recur)));
        stop->insert(new RetInst(DataType::I32,R(1)));
        recur->insert(new ArithmeticInst(Operator::SUB,DataType::I32,R(3),I(1),R(5)));
        recur->insert(new CallInst(DataType::I32,"f",{{DataType::I32,R(2)},{DataType::I32,R(1)},{DataType::I32,R(5)}},R(6)));
        recur->insert(new RetInst(DataType::I32,R(6)));
        (void)Analysis::AM.get<Analysis::CFG>(f);
        TCOPass pass; pass.runOnFunction(f); verify(f); assert(calls(f)==0);
        auto* h=headerOf(e,f);
        auto* a=dynamic_cast<PhiInst*>(h->insts[0]); auto* b=dynamic_cast<PhiInst*>(h->insts[1]); auto* n=dynamic_cast<PhiInst*>(h->insts[2]);
        assert(a&&b&&n);
        assert(a->incomingVals.at(L(e))==R(1) && b->incomingVals.at(L(e))==R(2));
        assert(a->incomingVals.at(L(recur))==b->res && b->incomingVals.at(L(recur))==a->res);
        assert(n->incomingVals.at(L(recur))==R(5));
        assert(dynamic_cast<RetInst*>(stop->insts.back())->res==a->res);
        auto* cfg=Analysis::AM.get<Analysis::CFG>(f); assert(cfg->invG_id[h->blockId].size()==2);
        const auto size=f.blocks.size(); pass.runOnFunction(f); assert(f.blocks.size()==size); verify(f);
        Analysis::AM.invalidate(f);
    }
    void multipleAndOldPhi()
    {
        Function f(new FuncDefInst(DataType::I32,"f",{{DataType::I32,R(1)}})); f.setMaxReg(6);
        auto* e=f.createBlock(); auto* a=f.createBlock(); auto* b=f.createBlock(); auto* c=f.createBlock();
        e->insert(new IcmpInst(DataType::I32,ICmpOp::EQ,R(1),I(0),R(2)));
        e->insert(new BrCondInst(R(2),L(c),L(a)));
        a->insert(new IcmpInst(DataType::I32,ICmpOp::EQ,R(1),I(1),R(3)));
        a->insert(new BrCondInst(R(3),L(c),L(b)));
        auto* p=new PhiInst(DataType::I32,R(4)); p->addIncoming(I(0),L(e)); p->addIncoming(R(1),L(a)); c->insert(p);
        c->insert(new CallInst(DataType::I32,"f",{{DataType::I32,R(4)}},R(5))); c->insert(new RetInst(DataType::I32,R(5)));
        b->insert(new CallInst(DataType::I32,"f",{{DataType::I32,I(0)}},R(6))); b->insert(new RetInst(DataType::I32,R(6)));
        TCOPass().runOnFunction(f); verify(f); assert(calls(f)==0);
        auto* h=headerOf(e,f); auto* arg=dynamic_cast<PhiInst*>(h->insts.front()); assert(arg&&arg->incomingVals.size()==3);
        assert(!p->incomingVals.count(L(e)) && p->incomingVals.at(L(h))==I(0) && p->incomingVals.at(L(a))==arg->res);
    }
    void entryTail()
    {
        Function f(new FuncDefInst(DataType::VOID,"f")); auto* e=f.createBlock();
        e->insert(new CallInst(DataType::VOID,"f")); e->insert(new RetInst(DataType::VOID));
        TCOPass().runOnFunction(f); verify(f); assert(calls(f)==0);
        auto* h=headerOf(e,f); assert(h->insts.size()==1);
        assert(dynamic_cast<BrUncondInst*>(h->insts.back())->target==L(h));
    }
    void mixed()
    {
        Function f(new FuncDefInst(DataType::I32,"f",{{DataType::I32,R(1)}})); f.setMaxReg(5);
        auto* e=f.createBlock(); auto* a=f.createBlock(); auto* b=f.createBlock();
        e->insert(new IcmpInst(DataType::I32,ICmpOp::EQ,R(1),I(0),R(2))); e->insert(new BrCondInst(R(2),L(a),L(b)));
        a->insert(new CallInst(DataType::I32,"f",{{DataType::I32,I(1)}},R(3))); a->insert(new RetInst(DataType::I32,R(3)));
        b->insert(new CallInst(DataType::I32,"f",{{DataType::I32,I(0)}},R(4)));
        b->insert(new ArithmeticInst(Operator::ADD,DataType::I32,R(4),I(1),R(5))); b->insert(new RetInst(DataType::I32,R(5)));
        TCOPass().runOnFunction(f); verify(f); assert(calls(f)==1);
    }
    void rejectStack()
    {
        Function f(new FuncDefInst(DataType::I32,"f")); f.setMaxReg(2); auto* e=f.createBlock();
        e->insert(new AllocaInst(DataType::I32,R(1),{2})); e->insert(new CallInst(DataType::I32,"f",R(2))); e->insert(new RetInst(DataType::I32,R(2)));
        TCOPass().runOnFunction(f); verify(f); assert(calls(f)==1 && f.blocks.size()==1);
    }
    void floatArgs()
    {
        Function f(new FuncDefInst(DataType::F32,"f",{{DataType::F32,R(1)}})); f.setMaxReg(2); auto* e=f.createBlock();
        e->insert(new CallInst(DataType::F32,"f",{{DataType::F32,getImmeF32Operand(2.0f)}},R(2))); e->insert(new RetInst(DataType::F32,R(2)));
        TCOPass().runOnFunction(f); verify(f); assert(calls(f)==0);
        auto* h=headerOf(e,f); auto* p=dynamic_cast<PhiInst*>(h->insts.front()); assert(p&&p->dt==DataType::F32&&p->incomingVals.at(L(h))==getImmeF32Operand(2.0f));
    }
}
int main()
{
    swapArgs(); multipleAndOldPhi(); entryTail(); mixed(); rejectStack(); floatArgs();
    std::cout << "TCO stage 5: all 6 test scenarios PASS\n";
}
