#include <middleend/pass/memory_cse.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <cassert>
#include <iostream>

using namespace ME;
using D = DataType;
namespace
{
    Operand* i(int v) { return getImmeI32Operand(v); }
    Operand* r(size_t v) { return getRegOperand(v); }
    Operand* g(const char* v) { return getGlobalOperand(v); }
    struct Fixture
    {
        Module module;
        ~Fixture() { for (auto* f : module.functions) Analysis::AM.invalidate(*f); }
        Function* function(const char* n, D rt = D::I32, FuncDefInst::argList args = {})
        {
            auto* f = new Function(new FuncDefInst(rt, n, args));
            module.functions.push_back(f);
            f->createBlock();
            f->setMaxReg(10);
            return f;
        }
        Block* entry(Function* f) { return f->blocks.begin()->second; }
        void add(Function* f, Instruction* x) { entry(f)->insertBack(x); }
        Operand* fresh(Function* f) { return r(f->getNewRegId()); }
        Operand* load(Function* f, Operand* ptr, D type = D::I32)
        { auto* v = fresh(f); add(f, new LoadInst(type, ptr, v)); return v; }
        Operand* gep(Function* f, Operand* ptr, Operand* index)
        { auto* v = fresh(f); add(f, new GEPInst(D::I32,D::I32,ptr,v,{}, {index})); return v; }
        Operand* alloc(Function* f)
        { auto* v = fresh(f); add(f,new AllocaInst(D::I32,v,{4})); return v; }
        Operand* call(Function* f, const char* name, CallInst::argList args={}, D rt=D::I32)
        { auto* v=rt==D::VOID?nullptr:fresh(f); add(f,new CallInst(rt,name,args,v)); return v; }
        void ret(Function* f, Operand* value=nullptr) { add(f,new RetInst(f->funcDef->retType,value)); }
        void run() { MemoryCSEPass pass; pass.runOnModule(module); }
    };
    size_t count(Function* f, Operator op)
    { size_t n=0; for(auto& [id,b]:f->blocks) { (void)id; for(auto* x:b->insts) if(x->opcode==op) ++n; } return n; }
    Operand* returned(Function* f) { return static_cast<RetInst*>(f->blocks.rbegin()->second->insts.back())->res; }
    void repeatedLoad()
    {
        Fixture t; auto* f=t.function("f",D::I32,{{D::PTR,r(1)},{D::I32,r(2)}});
        auto* p=t.gep(f,r(1),r(2)); auto* a=t.load(f,p);
        auto* q=t.gep(f,r(1),r(2)); t.ret(f,t.load(f,q)); t.run();
        assert(count(f,Operator::LOAD)==1 && returned(f)==a);
    }
    void storeForwarding()
    {
        Fixture t; auto* f=t.function("f"); auto* p=t.alloc(f); auto* q=t.gep(f,p,i(1));
        t.add(f,new StoreInst(D::I32,i(42),q)); t.ret(f,t.load(f,t.gep(f,p,i(1)))); t.run();
        assert(count(f,Operator::STORE)==1 && count(f,Operator::LOAD)==0 && returned(f)==i(42));
    }
    void disjointStore()
    {
        Fixture t; auto* f=t.function("f",D::I32,{{D::PTR,r(1)}});
        auto* p=t.gep(f,r(1),i(0)); auto* a=t.load(f,p);
        t.add(f,new StoreInst(D::I32,i(8),t.gep(f,r(1),i(1)))); t.ret(f,t.load(f,p)); t.run();
        assert(count(f,Operator::LOAD)==1 && returned(f)==a);
    }
    void possibleAlias()
    {
        Fixture t; auto* f=t.function("f",D::I32,{{D::PTR,r(1)},{D::PTR,r(2)}});
        t.load(f,r(1)); t.add(f,new StoreInst(D::I32,i(8),r(2))); auto* v=t.load(f,r(1)); t.ret(f,v); t.run();
        assert(count(f,Operator::LOAD)==2 && returned(f)==v);
    }
    void callModRef()
    {
        Fixture t; auto* w=t.function("write",D::VOID,{{D::PTR,r(1)}});
        t.add(w,new StoreInst(D::I32,i(8),r(1))); t.ret(w);
        auto* f=t.function("f"); auto* a=t.load(f,g("a"));
        t.call(f,"write",{{D::PTR,g("b")}},D::VOID);
        auto* b=t.load(f,g("a")); t.call(f,"write",{{D::PTR,g("a")}},D::VOID);
        auto* c=t.load(f,g("a")); t.ret(f,c); t.run();
        assert(count(f,Operator::LOAD)==2 && returned(f)==c);
        assert(a!=b);
    }
    void pureCalls()
    {
        Fixture t; auto* p=t.function("id",D::I32,{{D::I32,r(1)}}); t.ret(p,r(1));
        auto* f=t.function("f"); auto* a=t.call(f,"id",{{D::I32,i(3)}});
        t.call(f,"id",{{D::I32,i(4)}}); t.ret(f,t.call(f,"id",{{D::I32,i(3)}})); t.run();
        assert(count(f,Operator::CALL)==2 && returned(f)==a);
    }
    void sideEffectsAndUnknown()
    {
        Fixture t; auto* p=t.function("read"); t.ret(p,t.load(p,g("a")));
        auto* f=t.function("f"); t.load(f,g("a")); t.call(f,"unknown",{},D::VOID);
        t.load(f,g("a")); t.call(f,"read"); t.call(f,"read");
        t.call(f,"putint",{{D::I32,i(5)}},D::VOID); t.call(f,"putint",{{D::I32,i(5)}},D::VOID);
        t.ret(f,i(0)); t.run(); assert(count(f,Operator::LOAD)==2 && count(f,Operator::CALL)==5);
    }
    void boundaries()
    {
        Fixture t; auto* f=t.function("f",D::I32,{{D::PTR,r(1)}});
        auto* b=t.entry(f); t.load(f,r(1)); auto* next=f->createBlock();
        b->insertBack(new BrUncondInst(getLabelOperand(next->blockId)));
        auto* x=t.fresh(f); next->insertBack(new LoadInst(D::I32,r(1),x));
        next->insertBack(new StoreInst(D::I32,getUndefOperand(),r(1)));
        auto* y=t.fresh(f); next->insertBack(new LoadInst(D::I32,r(1),y));
        next->insertBack(new RetInst(D::I32,y)); t.run();
        assert(count(f,Operator::LOAD)==3 && returned(f)==y);
    }
    void floatAndMixedWidths()
    {
        Fixture t; auto* f=t.function("f",D::F32,{{D::PTR,r(1)}});
        auto* a=t.load(f,r(1),D::F32); t.load(f,r(1),D::I32);
        t.add(f,new StoreInst(D::I8,i(1),r(1))); auto* b=t.load(f,r(1),D::F32);
        t.ret(f,t.load(f,r(1),D::F32)); t.run();
        assert(a!=b && returned(f)==b && count(f,Operator::LOAD)==3);
    }
    void replacementChain()
    {
        Fixture t; auto* p=t.function("id",D::I32,{{D::I32,r(1)}}); t.ret(p,r(1));
        auto* f=t.function("f"); auto* a=t.load(f,g("a")); auto* b=t.load(f,g("a"));
        auto* x=t.call(f,"id",{{D::I32,a}}); t.ret(f,t.call(f,"id",{{D::I32,b}})); t.run();
        assert(count(f,Operator::LOAD)==1 && count(f,Operator::CALL)==1 && returned(f)==x);
        t.run(); assert(count(f,Operator::LOAD)==1 && count(f,Operator::CALL)==1);
    }
}
int main()
{
    repeatedLoad(); storeForwarding(); disjointStore(); possibleAlias(); callModRef(); pureCalls();
    sideEffectsAndUnknown(); boundaries(); floatAndMixedWidths(); replacementChain();
    std::cout << "MemoryCSE stage 8: all 10 test scenarios PASS\n";
}
