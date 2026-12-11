#include <middleend/pass/tco.h>
#include <cassert>
#include <iostream>

using namespace ME;
namespace
{
    Operand* R(size_t v) { return getRegOperand(v); }
    Operand* I(int v) { return getImmeI32Operand(v); }
    Operand* L(size_t v) { return getLabelOperand(v); }
    CallInst* self(Block* b, const char* name, size_t result, Operand* arg)
    {
        auto* c = new CallInst(DataType::I32, name, {{DataType::I32,arg}}, R(result));
        b->insert(c);
        return c;
    }
    void direct()
    {
        Function f(new FuncDefInst(DataType::I32,"sum",{{DataType::I32,R(1)}}));
        auto* b=f.createBlock(); auto* base=f.createBlock(); auto* tail=f.createBlock();
        b->insert(new IcmpInst(DataType::I32,ICmpOp::EQ,R(1),I(0),R(2)));
        b->insert(new BrCondInst(R(2),L(1),L(2)));
        base->insert(new RetInst(DataType::I32,I(0)));
        tail->insert(new ArithmeticInst(Operator::SUB,DataType::I32,R(1),I(1),R(3)));
        auto* c=self(tail,"sum",4,R(3)); auto* ret=new RetInst(DataType::I32,R(4)); tail->insert(ret);
        const auto r=TCO::analyze(f);
        assert(r.eligible && r.sites.size()==1 && r.sites[0].block==tail && r.sites[0].call==c && r.sites[0].ret==ret);
        assert(tail->insts.size()==3 && tail->insts.back()==ret); // analysis is read-only
        assert(TCO::analyze(f).sites.size()==1);
    }
    void multiple()
    {
        Function f(new FuncDefInst(DataType::I32,"f",{{DataType::I32,R(1)}}));
        auto* e=f.createBlock(); auto* a=f.createBlock(); auto* b=f.createBlock();
        e->insert(new IcmpInst(DataType::I32,ICmpOp::EQ,R(1),I(0),R(2))); e->insert(new BrCondInst(R(2),L(1),L(2)));
        self(a,"f",3,I(1)); a->insert(new RetInst(DataType::I32,R(3)));
        self(b,"f",4,I(2)); b->insert(new RetInst(DataType::I32,R(4)));
        auto r=TCO::analyze(f); assert(r.eligible && r.sites.size()==2);
    }
    void voidCall()
    {
        Function f(new FuncDefInst(DataType::VOID,"v",{{DataType::I32,R(1)}}));
        auto* b=f.createBlock(); b->insert(new CallInst(DataType::VOID,"v",{{DataType::I32,R(1)}}));
        b->insert(new RetInst(DataType::VOID));
        auto r=TCO::analyze(f); assert(r.eligible && r.sites.size()==1);
    }
    void nonTail()
    {
        Function f(new FuncDefInst(DataType::I32,"fact",{{DataType::I32,R(1)}}));
        auto* b=f.createBlock(); self(b,"fact",2,R(1));
        b->insert(new ArithmeticInst(Operator::MUL,DataType::I32,R(1),R(2),R(3)));
        b->insert(new RetInst(DataType::I32,R(3)));
        auto r=TCO::analyze(f); assert(r.eligible && r.sites.empty());
    }
    void wrongCalleeOrReturn()
    {
        Function f(new FuncDefInst(DataType::I32,"f",{{DataType::I32,R(1)}}));
        auto* b=f.createBlock(); self(b,"other",2,R(1)); b->insert(new RetInst(DataType::I32,R(2)));
        assert(TCO::analyze(f).sites.empty());
        auto* c=static_cast<CallInst*>(b->insts[0]); c->funcName="f";
        static_cast<RetInst*>(b->insts[1])->res=I(5);
        assert(TCO::analyze(f).sites.empty());
        static_cast<RetInst*>(b->insts[1])->res=R(2);
        c->args[0].first=DataType::F32;
        assert(TCO::analyze(f).sites.empty());
    }
    void stackAndPointer()
    {
        Function f(new FuncDefInst(DataType::I32,"f",{{DataType::I32,R(1)}}));
        auto* b=f.createBlock(); b->insert(new AllocaInst(DataType::I32,R(2),{3}));
        self(b,"f",3,R(1)); b->insert(new RetInst(DataType::I32,R(3)));
        assert(!TCO::analyze(f).eligible);
        Function g(new FuncDefInst(DataType::I32,"g",{{DataType::PTR,R(1)}}));
        auto* p=g.createBlock(); p->insert(new CallInst(DataType::I32,"g",{{DataType::PTR,R(1)}},R(2)));
        p->insert(new RetInst(DataType::I32,R(2)));
        assert(!TCO::analyze(g).eligible);
    }
    void stackIntrinsic()
    {
        Function f(new FuncDefInst(DataType::I32,"f",{{DataType::I32,R(1)}}));
        auto* b=f.createBlock(); b->insert(new CallInst(DataType::PTR,"llvm.stacksave",R(2)));
        b->insert(new CallInst(DataType::VOID,"llvm.stackrestore",{{DataType::PTR,R(2)}}));
        self(b,"f",3,R(1)); b->insert(new RetInst(DataType::I32,R(3)));
        assert(!TCO::analyze(f).eligible);
    }
    void mixedAndUnreachable()
    {
        Function f(new FuncDefInst(DataType::I32,"f",{{DataType::I32,R(1)}}));
        auto* e=f.createBlock(); auto* a=f.createBlock(); auto* b=f.createBlock(); auto* dead=f.createBlock();
        e->insert(new IcmpInst(DataType::I32,ICmpOp::EQ,R(1),I(0),R(2))); e->insert(new BrCondInst(R(2),L(1),L(2)));
        self(a,"f",3,R(1)); a->insert(new RetInst(DataType::I32,R(3)));
        self(b,"f",4,R(1)); b->insert(new ArithmeticInst(Operator::ADD,DataType::I32,R(4),I(1),R(5))); b->insert(new RetInst(DataType::I32,R(5)));
        self(dead,"f",6,I(0)); dead->insert(new RetInst(DataType::I32,R(6)));
        auto r=TCO::analyze(f); assert(r.eligible && r.sites.size()==1 && r.sites[0].block==a);
    }
    void floatAndZeroArgs()
    {
        Function f(new FuncDefInst(DataType::F32,"f",{{DataType::F32,R(1)}}));
        auto* b=f.createBlock(); b->insert(new CallInst(DataType::F32,"f",{{DataType::F32,R(1)}},R(2)));
        b->insert(new RetInst(DataType::F32,R(2))); assert(TCO::analyze(f).sites.size()==1);
        Function g(new FuncDefInst(DataType::I32,"g")); auto* e=g.createBlock();
        e->insert(new CallInst(DataType::I32,"g",R(1))); e->insert(new RetInst(DataType::I32,R(1)));
        assert(TCO::analyze(g).sites.size()==1);
    }
}
int main()
{
    direct(); multiple(); voidCall(); nonTail(); wrongCalleeOrReturn();
    stackAndPointer(); stackIntrinsic(); mixedAndUnreachable(); floatAndZeroArgs();
    std::cout << "TCO stage 4: all 9 test scenarios PASS\n";
}
