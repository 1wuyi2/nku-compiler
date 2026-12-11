#include <middleend/pass/analysis/function_effects.h>
#include <cassert>
#include <iostream>

using namespace ME;
using namespace ME::Analysis;
using D = DataType;
using M = ModRefResult;

namespace
{
    Operand* i(int v) { return getImmeI32Operand(v); }
    Operand* r(size_t n) { return getRegOperand(n); }
    Operand* g(const char* name) { return getGlobalOperand(name); }

    struct Fixture
    {
        Module module;
        Function* function(const char* name, D ret = D::I32, FuncDefInst::argList args = {})
        {
            auto* f = new Function(new FuncDefInst(ret, name, args));
            size_t maxReg = 0;
            for (const auto& [type, op] : args)
            {
                (void)type;
                if (op && op->getType() == OperandType::REG && op->getRegNum() > maxReg)
                    maxReg = op->getRegNum();
            }
            f->setMaxReg(maxReg);
            f->createBlock(); module.functions.push_back(f); return f;
        }
        Block* b(Function* f) { return f->blocks.begin()->second; }
        Operand* fresh(Function* f) { return r(f->getNewRegId()); }
        void add(Function* f, Instruction* inst) { b(f)->insertBack(inst); }
        Operand* load(Function* f, Operand* ptr)
        {
            auto* dst = fresh(f); add(f, new LoadInst(D::I32, ptr, dst)); return dst;
        }
        Operand* call(Function* f, const char* name, CallInst::argList args = {}, D ret = D::I32)
        {
            Operand* dst = ret == D::VOID ? nullptr : fresh(f);
            add(f, new CallInst(ret, name, args, dst)); return dst;
        }
        void ret(Function* f, Operand* value = nullptr) { add(f, new RetInst(f->funcDef->retType, value)); }
    };

    void pureAndReadOnly()
    {
        Fixture t;
        auto* square = t.function("square", D::I32, {{D::I32, r(1)}});
        auto* result = t.fresh(square);
        t.add(square, new ArithmeticInst(Operator::MUL, D::I32, r(1), r(1), result)); t.ret(square, result);
        auto* reader = t.function("reader"); t.ret(reader, t.load(reader, g("g")));
        auto* caller = t.function("caller"); t.ret(caller, i(0));
        FunctionEffects e(t.module); AliasAnalysis aa(*caller);
        CallInst p(D::I32, "square", {{D::I32, i(5)}}, r(100));
        CallInst q(D::I32, "reader", r(101));
        assert(e.getSummary("square").isPure());
        assert(e.canReuseCall(p) && !e.canReuseCall(q));
        assert(e.getSummary("reader").reads.globals.count("g") == 1);
        assert(e.queryCallModRef(p, {g("g"), 4}, aa) == M::NoModRef);
        assert(e.queryCallModRef(q, {g("g"), 4}, aa) == M::Ref);
        assert(e.queryCallModRef(q, {g("other"), 4}, aa) == M::NoModRef);
    }

    void globalWritesAndTransitive()
    {
        Fixture t;
        auto* top = t.function("a_top", D::VOID); t.call(top, "z_middle", {}, D::VOID); t.ret(top);
        auto* mid = t.function("z_middle", D::VOID); t.call(mid, "zz_writer", {}, D::VOID); t.ret(mid);
        auto* writer = t.function("zz_writer", D::VOID);
        t.add(writer, new StoreInst(D::I32, t.load(writer, g("source")), g("destination"))); t.ret(writer);
        FunctionEffects e(t.module); AliasAnalysis aa(*top);
        const auto s = e.getSummary("a_top");
        assert(s.reads.globals.count("source") && s.writes.globals.count("destination"));
        CallInst c(D::VOID, "a_top");
        assert(e.queryCallModRef(c, {g("source"), 4}, aa) == M::Ref);
        assert(e.queryCallModRef(c, {g("destination"), 4}, aa) == M::Mod);
        assert(e.queryCallModRef(c, {g("other"), 4}, aa) == M::NoModRef);
    }

    void parameterMapping()
    {
        Fixture t;
        auto* leaf = t.function("leaf", D::VOID, {{D::PTR,r(1)}, {D::PTR,r(2)}});
        t.add(leaf, new StoreInst(D::I32, t.load(leaf,r(1)), r(2))); t.ret(leaf);
        auto* wrap = t.function("wrap", D::VOID, {{D::PTR,r(1)}, {D::PTR,r(2)}});
        auto* sub = t.fresh(wrap);
        t.add(wrap, new GEPInst(D::I32,D::I32,r(2),sub,{}, {i(2)}));
        t.call(wrap,"leaf",{{D::PTR,sub},{D::PTR,r(1)}},D::VOID); t.ret(wrap);
        auto* caller = t.function("caller",D::VOID);
        auto* a = t.fresh(caller); auto* b = t.fresh(caller);
        t.add(caller,new AllocaInst(D::I32,a,{8})); t.add(caller,new AllocaInst(D::I32,b,{8})); t.ret(caller);
        FunctionEffects e(t.module); AliasAnalysis aa(*caller); AliasAnalysis wrapAA(*wrap);
        const auto s = e.getSummary("wrap");
        assert(s.reads.parameters == std::set<size_t>{1}); assert(s.writes.parameters == std::set<size_t>{0});
        CallInst c(D::VOID,"wrap",{{D::PTR,a},{D::PTR,b}});
        assert(e.queryCallModRef(c,{a,4},aa)==M::Mod && e.queryCallModRef(c,{b,4},aa)==M::Ref);
        CallInst same(D::VOID,"wrap",{{D::PTR,a},{D::PTR,a}});
        assert(e.queryCallModRef(same,{a,4},aa)==M::ModRef);
        CallInst maybe(D::VOID,"leaf",{{D::PTR,r(1)},{D::PTR,r(2)}});
        assert(e.queryCallModRef(maybe,{r(1),4},wrapAA)==M::ModRef);
    }

    void localObjects()
    {
        Fixture t;
        auto* writer = t.function("writer", D::VOID, {{D::PTR,r(1)}});
        t.add(writer,new StoreInst(D::I32,i(3),r(1))); t.ret(writer);
        auto* local = t.function("local"); auto* a=t.fresh(local);
        t.add(local,new AllocaInst(D::I32,a,{4})); t.call(local,"writer",{{D::PTR,a}},D::VOID);
        t.ret(local,t.load(local,a));
        auto* caller=t.function("caller"); t.ret(caller,i(0));
        FunctionEffects e(t.module); AliasAnalysis aa(*caller);
        const auto s=e.getSummary("local"); assert(s.reads.empty() && s.writes.empty() && s.unstable);
        CallInst c(D::I32,"local",r(100));
        assert(!e.canReuseCall(c)); assert(e.queryCallModRef(c,{g("g"),4},aa)==M::NoModRef);
    }

    void runtimeCalls()
    {
        Fixture t; auto* f=t.function("f"); auto* a=t.fresh(f); auto* b=t.fresh(f);
        t.add(f,new AllocaInst(D::I32,a,{8})); t.add(f,new AllocaInst(D::I32,b,{8})); t.ret(f,i(0));
        FunctionEffects e(t.module); AliasAnalysis aa(*f);
        CallInst input(D::I32,"getint",r(100));
        CallInst get(D::I32,"getarray",{{D::PTR,a}},r(101));
        CallInst put(D::VOID,"putarray",{{D::I32,i(8)},{D::PTR,a}});
        CallInst fill(D::VOID,"llvm.memset.p0.i32",{{D::PTR,a},{D::I8,i(0)},{D::I32,i(32)},{D::I1,i(0)}});
        assert(!e.canReuseCall(input) && !e.canReuseCall(get));
        assert(e.queryCallModRef(input,{a,4},aa)==M::NoModRef);
        assert(e.queryCallModRef(get,{a,4},aa)==M::Mod && e.queryCallModRef(get,{b,4},aa)==M::NoModRef);
        assert(e.queryCallModRef(put,{a,4},aa)==M::Ref && e.queryCallModRef(put,{b,4},aa)==M::NoModRef);
        assert(e.queryCallModRef(fill,{a,4},aa)==M::Mod && e.queryCallModRef(fill,{b,4},aa)==M::NoModRef);
    }

    void unknownAndUndef()
    {
        Fixture t;
        auto* bad=t.function("bad"); t.ret(bad,t.call(bad,"external_unknown"));
        auto* undef=t.function("unstable"); t.ret(undef,getUndefOperand());
        auto* f=t.function("f"); t.ret(f,i(0));
        FunctionEffects e(t.module); AliasAnalysis aa(*f);
        CallInst c(D::I32,"bad",r(100)); CallInst restore(D::VOID,"llvm.stackrestore");
        CallInst wrong(D::I32,"getarray",r(101)); CallInst u(D::I32,"unstable",r(102));
        assert(e.getSummary("bad").writes.unknown && e.getSummary("bad").observable);
        assert(!e.canReuseCall(c) && !e.canReuseCall(u));
        assert(e.queryCallModRef(c,{g("g"),4},aa)==M::ModRef);
        assert(e.queryCallModRef(restore,{g("g"),4},aa)==M::ModRef);
        assert(e.queryCallModRef(wrong,{g("g"),4},aa)==M::ModRef);
    }

    void recursiveFixedPoint()
    {
        Fixture t;
        auto* a=t.function("a",D::VOID,{{D::PTR,r(1)},{D::PTR,r(2)}});
        t.call(a,"b",{{D::PTR,r(2)},{D::PTR,r(1)}},D::VOID); t.ret(a);
        auto* b=t.function("b",D::VOID,{{D::PTR,r(1)},{D::PTR,r(2)}});
        t.add(b,new StoreInst(D::I32,i(1),r(1)));
        t.call(b,"a",{{D::PTR,r(1)},{D::PTR,r(2)}},D::VOID); t.ret(b);
        FunctionEffects e(t.module);
        const std::set<size_t> both{0,1};
        assert(e.getSummary("a").writes.parameters==both && e.getSummary("b").writes.parameters==both);
    }

    void observablePropagationAndSignatures()
    {
        Fixture t;
        auto* out=t.function("output",D::I32,{{D::I32,r(1)}});
        t.call(out,"putint",{{D::I32,r(1)}},D::VOID); t.ret(out,r(1));
        auto* wrap=t.function("wrap",D::I32,{{D::I32,r(1)}}); t.ret(wrap,t.call(wrap,"output",{{D::I32,r(1)}}));
        auto* id=t.function("id",D::I32,{{D::I32,r(1)}}); t.ret(id,r(1));
        FunctionEffects e(t.module); AliasAnalysis aa(*wrap);
        CallInst c(D::I32,"wrap",{{D::I32,i(3)}},r(100));
        CallInst wrong(D::I32,"id",{{D::F32,getImmeF32Operand(1.0f)}},r(101));
        CallInst u(D::I32,"id",{{D::I32,getUndefOperand()}},r(102));
        assert(e.getSummary("wrap").observable && !e.canReuseCall(c));
        assert(e.queryCallModRef(c,{g("g"),4},aa)==M::NoModRef);
        assert(!e.canReuseCall(wrong) && !e.canReuseCall(u));
        assert(e.queryCallModRef(wrong,{g("g"),4},aa)==M::ModRef);
    }
}

int main()
{
    pureAndReadOnly(); globalWritesAndTransitive(); parameterMapping(); localObjects();
    runtimeCalls(); unknownAndUndef(); recursiveFixedPoint(); observablePropagationAndSignatures();
    std::cout << "FunctionEffects stage 7: all 8 test scenarios PASS\n";
}
