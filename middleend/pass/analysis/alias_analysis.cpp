#include <middleend/pass/analysis/alias_analysis.h>
#include <limits>

namespace ME::Analysis
{
    namespace
    {
        constexpr int64_t MIN = std::numeric_limits<int64_t>::min();
        constexpr int64_t MAX = std::numeric_limits<int64_t>::max();

        bool checkedAdd(int64_t a, int64_t b, int64_t& out)
        {
            if ((b > 0 && a > MAX - b) || (b < 0 && a < MIN - b)) return false;
            out = a + b;
            return true;
        }

        // Strides are always positive. Do not overflow signed host arithmetic.
        bool checkedScale(int64_t index, int64_t stride, int64_t& out)
        {
            if (stride <= 0 || index > MAX / stride || index < MIN / stride) return false;
            out = index * stride;
            return true;
        }

        bool samePointer(Operand* a, Operand* b)
        {
            if (!a || !b || a->getType() != b->getType()) return false;
            if (a->getType() == OperandType::REG) return a->getRegNum() == b->getRegNum();
            if (a->getType() == OperandType::GLOBAL)
                return static_cast<GlobalOperand*>(a)->name == static_cast<GlobalOperand*>(b)->name;
            return false; // undef is not a stable pointer identity
        }

        PointerInfo loseOffset(PointerInfo info)
        {
            info.offsetKnown = false;
            info.byteOffset = 0;
            info.terms.clear();
            return info;
        }

        bool addIndex(PointerInfo& info, Operand* index, DataType indexType, int64_t stride)
        {
            if (!index) return false;
            if (index->getType() == OperandType::IMMEI32)
            {
                int64_t contribution = 0;
                // The framework uses the i32 immediate object for small i64 constants too.
                return checkedScale(static_cast<ImmeI32Operand*>(index)->value, stride, contribution) &&
                       checkedAdd(info.byteOffset, contribution, info.byteOffset);
            }
            if (index->getType() == OperandType::REG)
            {
                auto& coefficient = info.terms[{indexType, index->getRegNum()}];
                return checkedAdd(coefficient, stride, coefficient);
            }
            return false;
        }

        bool differentObjects(const PointerInfo& a, const PointerInfo& b)
        {
            if (a.kind == BaseKind::Unknown || b.kind == BaseKind::Unknown) return false;
            // A current-frame alloca is distinct from other live allocations,
            // globals, and pointers passed in by the caller. SysY has no
            // arbitrary integer-to-pointer casts or global alias declarations.
            if (a.kind == BaseKind::Local || b.kind == BaseKind::Local)
                return a.kind != b.kind || !samePointer(a.base, b.base);
            return a.kind == BaseKind::Global && b.kind == BaseKind::Global && !samePointer(a.base, b.base);
        }
    }

    AliasAnalysis::AliasAnalysis(Function& function) : definitions(IRUtils::buildDefMap(function))
    {
        if (function.funcDef)
            for (const auto& [type, operand] : function.funcDef->argRegs)
                if (type == DataType::PTR && operand && operand->getType() == OperandType::REG)
                    pointerParameters.insert(operand->getRegNum());
    }

    size_t AliasAnalysis::byteWidth(DataType type)
    {
        switch (type)
        {
            case DataType::I1:
            case DataType::I8: return 1;
            case DataType::I32:
            case DataType::F32: return 4;
            case DataType::I64:
            case DataType::DOUBLE: return 8;
            default: return 0; // no target-dependent pointer width assumption
        }
    }

    PointerInfo AliasAnalysis::describe(Operand* ptr) const
    {
        std::set<size_t> visiting;
        return describeImpl(ptr, visiting);
    }

    PointerInfo AliasAnalysis::describeImpl(Operand* ptr, std::set<size_t>& visiting) const
    {
        if (!ptr) return {};
        if (ptr->getType() == OperandType::GLOBAL) return {BaseKind::Global, ptr, true, 0, {}};
        if (ptr->getType() != OperandType::REG) return {};
        const size_t reg = ptr->getRegNum();
        if (!visiting.insert(reg).second) return {};
        if (pointerParameters.count(reg)) return {BaseKind::Parameter, ptr, true, 0, {}};
        auto it = definitions.find(reg);
        if (it == definitions.end()) return {};
        if (dynamic_cast<AllocaInst*>(it->second)) return {BaseKind::Local, ptr, true, 0, {}};
        auto* gep = dynamic_cast<GEPInst*>(it->second);
        if (!gep) return {}; // pointer phi, pointer load, call, unsupported definition

        PointerInfo info = describeImpl(gep->basePtr, visiting);
        if (!info.offsetKnown) return info;
        if ((gep->idxType != DataType::I32 && gep->idxType != DataType::I64) ||
            gep->idxs.size() > gep->dims.size() + 1) return loseOffset(info);
        const size_t width = byteWidth(gep->dt);
        if (width == 0) return loseOffset(info);

        // For [D0 x [D1 x ... T]], the first GEP index steps over
        // the entire aggregate; each later index steps over one subobject.
        std::vector<int64_t> strides(gep->dims.size() + 1, static_cast<int64_t>(width));
        for (size_t i = gep->dims.size(); i > 0; --i)
        {
            if (gep->dims[i - 1] <= 0 || !checkedScale(gep->dims[i - 1], strides[i], strides[i - 1]))
                return loseOffset(info);
        }
        for (size_t i = 0; i < gep->idxs.size(); ++i)
            if (!addIndex(info, gep->idxs[i], gep->idxType, strides[i])) return loseOffset(info);
        return info;
    }

    AliasResult AliasAnalysis::queryAlias(MemoryLocation a, MemoryLocation b) const
    {
        if (!a.ptr || !b.ptr) return AliasResult::MayAlias;
        if (samePointer(a.ptr, b.ptr))
            return a.bytes != 0 && a.bytes == b.bytes ? AliasResult::MustAlias : AliasResult::MayAlias;

        const PointerInfo lhs = describe(a.ptr);
        const PointerInfo rhs = describe(b.ptr);
        if (differentObjects(lhs, rhs)) return AliasResult::NoAlias;
        if (lhs.kind == BaseKind::Unknown || lhs.kind != rhs.kind || !samePointer(lhs.base, rhs.base) ||
            !lhs.offsetKnown || !rhs.offsetKnown || lhs.terms != rhs.terms || a.bytes == 0 || b.bytes == 0)
            return AliasResult::MayAlias;

        if (lhs.byteOffset == rhs.byteOffset && a.bytes == b.bytes) return AliasResult::MustAlias;
        if (a.bytes > static_cast<uint64_t>(MAX) || b.bytes > static_cast<uint64_t>(MAX))
            return AliasResult::MayAlias;
        int64_t lhsEnd = 0, rhsEnd = 0;
        if (!checkedAdd(lhs.byteOffset, static_cast<int64_t>(a.bytes), lhsEnd) ||
            !checkedAdd(rhs.byteOffset, static_cast<int64_t>(b.bytes), rhsEnd)) return AliasResult::MayAlias;
        if (lhsEnd <= rhs.byteOffset || rhsEnd <= lhs.byteOffset) return AliasResult::NoAlias;
        return AliasResult::MayAlias;
    }

    ModRefResult AliasAnalysis::queryInstModRef(Instruction& inst, MemoryLocation location) const
    {
        if (auto* load = dynamic_cast<LoadInst*>(&inst))
            return queryAlias({load->ptr, byteWidth(load->dt)}, location) == AliasResult::NoAlias
                ? ModRefResult::NoModRef : ModRefResult::Ref;
        if (auto* store = dynamic_cast<StoreInst*>(&inst))
            return queryAlias({store->ptr, byteWidth(store->dt)}, location) == AliasResult::NoAlias
                ? ModRefResult::NoModRef : ModRefResult::Mod;
        // Unknown external calls and stack lifetime intrinsics must remain barriers.
        if (dynamic_cast<CallInst*>(&inst)) return ModRefResult::ModRef;
        if (dynamic_cast<ArithmeticInst*>(&inst) || dynamic_cast<IcmpInst*>(&inst) ||
            dynamic_cast<FcmpInst*>(&inst) || dynamic_cast<AllocaInst*>(&inst) ||
            dynamic_cast<GEPInst*>(&inst) || dynamic_cast<SI2FPInst*>(&inst) ||
            dynamic_cast<FP2SIInst*>(&inst) || dynamic_cast<ZextInst*>(&inst) ||
            dynamic_cast<PhiInst*>(&inst) || inst.isTerminator()) return ModRefResult::NoModRef;
        return ModRefResult::ModRef;
    }
}
