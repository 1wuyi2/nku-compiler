#include <middleend/pass/analysis/alias_analysis.h>
#include <cassert>
#include <iostream>
#include <limits>

using namespace ME;
using namespace ME::Analysis;

namespace
{
    using A = AliasResult;
    using M = ModRefResult;
    Operand* i(int n) { return getImmeI32Operand(n); }
    Operand* r(size_t n) { return getRegOperand(n); }

    struct Fixture
    {
        Function f{new FuncDefInst(DataType::VOID, "alias_test",
            {{DataType::PTR, r(1)}, {DataType::PTR, r(2)}, {DataType::I32, r(3)},
             {DataType::I32, r(4)}, {DataType::I64, r(5)}})};
        Block* b = f.createBlock();
        Fixture() { f.setMaxReg(5); }
        Operand* alloc(std::vector<int> dims, DataType type = DataType::I32, Operand* count = nullptr)
        {
            auto* result = r(f.getNewRegId());
            auto* inst = new AllocaInst(type, result, dims);
            inst->dynamicCount = count;
            b->insertBack(inst);
            return result;
        }
        Operand* gep(Operand* base, std::vector<int> dims, std::vector<Operand*> indices,
                     DataType type = DataType::I32, DataType idx = DataType::I32)
        {
            auto* result = r(f.getNewRegId());
            b->insertBack(new GEPInst(type, idx, base, result, dims, indices));
            return result;
        }
        void end() { b->insertBack(new RetInst(DataType::VOID)); }
    };

    void distinctObjects()
    {
        Fixture t;
        auto* a = t.alloc({4}); auto* b = t.alloc({4});
        auto* p = t.gep(a, {4}, {i(0), r(3)});
        auto* q = t.gep(b, {4}, {i(0), r(4)});
        auto* g = getGlobalOperand("g"); auto* h = getGlobalOperand("h");
        t.end(); AliasAnalysis aa(t.f);
        assert(aa.queryAlias(p, 4, q, 4) == A::NoAlias);
        assert(aa.queryAlias(p, 4, g, 4) == A::NoAlias);
        assert(aa.queryAlias(p, 4, r(1), 4) == A::NoAlias);
        assert(aa.queryAlias(g, 4, h, 4) == A::NoAlias);
        assert(aa.queryAlias(g, 4, r(1), 4) == A::MayAlias);
        assert(aa.queryAlias(r(1), 4, r(2), 4) == A::MayAlias);
    }

    void rowMajorAndNestedGep()
    {
        Fixture t; auto* a = t.alloc({2, 3});
        auto* p = t.gep(a, {2, 3}, {i(0), i(1), i(0)});
        auto* q = t.gep(a, {2, 3}, {i(0), i(0), i(2)});
        auto* row = t.gep(a, {2, 3}, {i(0), i(1)});
        auto* nested = t.gep(row, {3}, {i(0), i(0)});
        auto* linear = t.gep(a, {}, {i(3)}, DataType::I32, DataType::I64);
        t.end(); AliasAnalysis aa(t.f);
        assert(aa.describe(p).byteOffset == 12 && aa.describe(q).byteOffset == 8);
        assert(aa.describe(row).byteOffset == 12);
        assert(aa.queryAlias(p, 4, q, 4) == A::NoAlias);
        assert(aa.queryAlias(p, 4, nested, 4) == A::MustAlias);
        assert(aa.queryAlias(p, 4, linear, 4) == A::MustAlias);
        assert(aa.queryAlias(q, 8, p, 4) == A::MayAlias);
    }

    void parametersAndSymbolicIndices()
    {
        Fixture t;
        auto* a = t.gep(r(1), {}, {r(3)});
        auto* b = t.gep(r(1), {}, {r(3)});
        auto* c = t.gep(r(1), {}, {r(4)});
        auto* d = t.gep(r(2), {}, {r(3)});
        auto* next = t.gep(a, {}, {i(1)});
        auto* base = t.gep(r(1), {}, {i(0)});
        t.end(); AliasAnalysis aa(t.f);
        assert(aa.describe(a).kind == BaseKind::Parameter);
        assert(aa.describe(a).terms.at({DataType::I32, 3}) == 4);
        assert(aa.queryAlias(a, 4, b, 4) == A::MustAlias);
        assert(aa.queryAlias(a, 4, c, 4) == A::MayAlias);
        assert(aa.queryAlias(a, 4, d, 4) == A::MayAlias);
        assert(aa.queryAlias(a, 4, next, 4) == A::NoAlias);
        assert(aa.queryAlias(base, 4, r(1), 4) == A::MustAlias);
    }

    void accessWidthsAndOverlap()
    {
        Fixture t; auto* a = t.alloc({16}, DataType::I8);
        auto* p = t.gep(a, {}, {i(2)}, DataType::I8);
        auto* q = t.gep(a, {}, {i(4)}, DataType::I8);
        t.end(); AliasAnalysis aa(t.f);
        assert(AliasAnalysis::byteWidth(DataType::I1) == 1);
        assert(AliasAnalysis::byteWidth(DataType::F32) == 4);
        assert(AliasAnalysis::byteWidth(DataType::I64) == 8);
        assert(AliasAnalysis::byteWidth(DataType::PTR) == 0);
        assert(aa.queryAlias(p, 4, p, 4) == A::MustAlias);
        assert(aa.queryAlias(p, 4, p, 8) == A::MayAlias);
        assert(aa.queryAlias(p, 4, q, 4) == A::MayAlias);
        assert(aa.queryAlias(p, 2, q, 4) == A::NoAlias);
        assert(aa.queryAlias(p, 0, q, 4) == A::MayAlias);
    }

    void tensorAndIndexWidths()
    {
        Fixture t;
        auto* a = t.alloc({}, DataType::F32, r(5));
        auto* p = t.gep(a, {}, {r(5)}, DataType::F32, DataType::I64);
        auto* q = t.gep(a, {}, {r(5)}, DataType::F32, DataType::I64);
        auto* next = t.gep(p, {}, {i(1)}, DataType::F32, DataType::I64);
        auto* n = t.gep(a, {}, {i(-1)}, DataType::F32, DataType::I64);
        t.end(); AliasAnalysis aa(t.f);
        assert(aa.describe(p).kind == BaseKind::Local);
        assert(aa.describe(p).terms.at({DataType::I64, 5}) == 4);
        assert(aa.queryAlias(p, 4, q, 4) == A::MustAlias);
        assert(aa.queryAlias(p, 4, next, 4) == A::NoAlias);
        assert(aa.describe(n).byteOffset == -4);
        // A dynamic i64 index is not conflated with an i32 index.
        PointerInfo info = aa.describe(p);
        assert(info.terms.count({DataType::I32, 5}) == 0);
    }

    void unknownAndOverflow()
    {
        Fixture t; auto* a = t.alloc({4});
        auto* unknown = r(t.f.getNewRegId());
        t.b->insertBack(new CallInst(DataType::PTR, "unknown", unknown));
        auto* p = t.gep(a, {}, {getUndefOperand()});
        const int huge = std::numeric_limits<int>::max();
        auto* q = t.gep(a, {huge, huge, huge}, {i(1)});
        t.end(); AliasAnalysis aa(t.f);
        assert(aa.describe(unknown).kind == BaseKind::Unknown);
        assert(aa.queryAlias(unknown, 4, a, 4) == A::MayAlias);
        assert(aa.queryAlias(unknown, 4, unknown, 4) == A::MustAlias);
        assert(aa.queryAlias(getUndefOperand(), 4, getUndefOperand(), 4) == A::MayAlias);
        assert(!aa.describe(p).offsetKnown && !aa.describe(q).offsetKnown);
        assert(aa.queryAlias(p, 4, a, 4) == A::MayAlias);
        assert(aa.queryAlias(q, 4, a, 4) == A::MayAlias);
    }

    void modRef()
    {
        Fixture t; auto* a = t.alloc({4});
        auto* p = t.gep(a, {}, {i(0)}); auto* q = t.gep(a, {}, {i(1)});
        t.end(); AliasAnalysis aa(t.f);
        LoadInst load(DataType::I32, p, r(100));
        StoreInst store(DataType::I32, i(7), p);
        ArithmeticInst add(Operator::ADD, DataType::I32, i(1), i(2), r(101));
        CallInst external(DataType::VOID, "unknown");
        CallInst restore(DataType::VOID, "llvm.stackrestore");
        assert(aa.queryInstModRef(load, {p, 4}) == M::Ref);
        assert(aa.queryInstModRef(load, {q, 4}) == M::NoModRef);
        assert(aa.queryInstModRef(store, {p, 4}) == M::Mod);
        assert(aa.queryInstModRef(store, {q, 4}) == M::NoModRef);
        assert(aa.queryInstModRef(add, {p, 4}) == M::NoModRef);
        assert(aa.queryInstModRef(external, {p, 4}) == M::ModRef);
        assert(aa.queryInstModRef(restore, {p, 4}) == M::ModRef);
    }

    void globalGepAndSubarrays()
    {
        Fixture t; auto* a = getGlobalOperand("global_array");
        auto* p = t.gep(a, {2, 3}, {i(0), i(1), i(1)});
        auto* q = t.gep(a, {3}, {i(1), i(1)});
        auto* z = t.gep(a, {}, {i(0)});
        t.end(); AliasAnalysis aa(t.f);
        assert(aa.describe(p).kind == BaseKind::Global);
        assert(aa.describe(p).byteOffset == 16);
        assert(aa.queryAlias(p, 4, q, 4) == A::MustAlias);
        assert(aa.queryAlias(a, 4, z, 4) == A::MustAlias);
        assert(aa.queryAlias(p, 4, z, 4) == A::NoAlias);
    }
}

int main()
{
    distinctObjects(); rowMajorAndNestedGep(); parametersAndSymbolicIndices(); accessWidthsAndOverlap();
    tensorAndIndexWidths(); unknownAndOverflow(); modRef(); globalGepAndSubarrays();
    std::cout << "AliasAnalysis stage 6: all 8 test scenarios PASS\n";
}
