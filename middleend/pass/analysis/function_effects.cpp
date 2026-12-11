#include <middleend/pass/analysis/function_effects.h>
#include <initializer_list>
#include <memory>
#include <queue>

namespace ME::Analysis
{
    bool MemoryEffects::empty() const { return !unknown && globals.empty() && parameters.empty(); }
    bool MemoryEffects::operator==(const MemoryEffects& o) const
    {
        return unknown == o.unknown && globals == o.globals && parameters == o.parameters;
    }
    bool FunctionEffectSummary::isPure() const
    {
        return reads.empty() && writes.empty() && !observable && !unstable;
    }
    bool FunctionEffectSummary::operator==(const FunctionEffectSummary& o) const
    {
        return reads == o.reads && writes == o.writes && observable == o.observable && unstable == o.unstable;
    }

    namespace
    {
        FunctionEffectSummary unknownEffects()
        {
            FunctionEffectSummary s;
            s.reads.unknown = s.writes.unknown = s.observable = s.unstable = true;
            return s;
        }

        bool scalar(DataType t) { return t == DataType::I32 || t == DataType::F32; }

        bool signature(const CallInst& c, DataType ret, std::initializer_list<DataType> args)
        {
            if (c.retType != ret || c.args.size() != args.size()) return false;
            size_t i = 0;
            for (DataType t : args)
            {
                if (c.args[i].first != t || !c.args[i].second) return false;
                ++i;
            }
            return true;
        }

        bool signature(const CallInst& c, const FuncDefInst& f)
        {
            if (c.retType != f.retType || c.args.size() != f.argRegs.size()) return false;
            for (size_t i = 0; i < c.args.size(); ++i)
                if (c.args[i].first != f.argRegs[i].first || !c.args[i].second) return false;
            return true;
        }

        // Only the bundled SysY ABI is recognized. Its I/O state is observable,
        // but scalar I/O does not access a SysY program's data objects.
        FunctionEffectSummary externalEffects(const CallInst& c)
        {
            using D = DataType;
            const std::string& n = c.funcName;
            FunctionEffectSummary s;
            s.observable = true;
            if (((n == "getint" || n == "getch") && signature(c, D::I32, {})) ||
                (n == "getfloat" && signature(c, D::F32, {})) ||
                ((n == "putint" || n == "putch") && signature(c, D::VOID, {D::I32})) ||
                (n == "putfloat" && signature(c, D::VOID, {D::F32}))) return s;
            if ((n == "getarray" || n == "getfarray") && signature(c, D::I32, {D::PTR}))
            {
                s.writes.parameters.insert(0); return s;
            }
            if ((n == "putarray" || n == "putfarray") && signature(c, D::VOID, {D::I32, D::PTR}))
            {
                s.reads.parameters.insert(1); return s;
            }
            if ((n == "llvm.memset.p0.i32" && signature(c, D::VOID, {D::PTR, D::I8, D::I32, D::I1})) ||
                (n == "llvm.memset.p0.i64" && signature(c, D::VOID, {D::PTR, D::I8, D::I64, D::I1})))
            {
                // Keep even nonvolatile memset as non-reusable. Width is
                // intentionally unknown, so the whole destination is clobbered.
                s.writes.parameters.insert(0); return s;
            }
            // Includes stack lifetime intrinsics, timing, trap and unknown calls.
            return unknownEffects();
        }

        using ParamMap = std::map<size_t, size_t>;
        void addAccess(MemoryEffects& out, Operand* ptr, const AliasAnalysis& aa, const ParamMap& params)
        {
            PointerInfo info = aa.describe(ptr);
            switch (info.kind)
            {
                case BaseKind::Local: return; // current frame only
                case BaseKind::Global:
                    if (info.base && info.base->getType() == OperandType::GLOBAL)
                    {
                        out.globals.insert(static_cast<GlobalOperand*>(info.base)->name); return;
                    }
                    break;
                case BaseKind::Parameter:
                    if (info.base && info.base->getType() == OperandType::REG)
                    {
                        auto p = params.find(info.base->getRegNum());
                        if (p != params.end()) { out.parameters.insert(p->second); return; }
                    }
                    break;
                case BaseKind::Unknown: break;
            }
            out.unknown = true;
        }

        void translate(MemoryEffects& out, const MemoryEffects& in, const CallInst& call,
                       const AliasAnalysis& aa, const ParamMap& params)
        {
            out.unknown = out.unknown || in.unknown;
            out.globals.insert(in.globals.begin(), in.globals.end());
            for (size_t i : in.parameters)
            {
                if (i >= call.args.size() || call.args[i].first != DataType::PTR)
                    out.unknown = true;
                else
                    addAccess(out, call.args[i].second, aa, params);
            }
        }

        bool supported(Instruction& inst)
        {
            return dynamic_cast<LoadInst*>(&inst) || dynamic_cast<StoreInst*>(&inst) ||
                   dynamic_cast<ArithmeticInst*>(&inst) || dynamic_cast<IcmpInst*>(&inst) ||
                   dynamic_cast<FcmpInst*>(&inst) || dynamic_cast<AllocaInst*>(&inst) ||
                   dynamic_cast<GEPInst*>(&inst) || dynamic_cast<CallInst*>(&inst) ||
                   dynamic_cast<SI2FPInst*>(&inst) || dynamic_cast<FP2SIInst*>(&inst) ||
                   dynamic_cast<ZextInst*>(&inst) || dynamic_cast<PhiInst*>(&inst) ||
                   dynamic_cast<RetInst*>(&inst) || dynamic_cast<BrCondInst*>(&inst) ||
                   dynamic_cast<BrUncondInst*>(&inst);
        }

        struct LocalInfo
        {
            std::unique_ptr<AliasAnalysis> aa;
            ParamMap params;
            FunctionEffectSummary direct;
            std::vector<CallInst*> calls;
        };

        LocalInfo scan(Function& f)
        {
            LocalInfo l;
            l.aa = std::make_unique<AliasAnalysis>(f);
            if (f.blocks.empty()) l.direct = unknownEffects();
            for (size_t i = 0; i < f.funcDef->argRegs.size(); ++i)
            {
                const auto& [t, op] = f.funcDef->argRegs[i];
                if (t == DataType::PTR && op && op->getType() == OperandType::REG)
                    l.params.emplace(op->getRegNum(), i);
            }
            if (f.funcDef->retType == DataType::PTR) l.direct = unknownEffects();
            for (auto& [id, block] : f.blocks)
            {
                (void)id;
                for (Instruction* inst : block->insts)
                {
                    if (!supported(*inst)) { l.direct = unknownEffects(); continue; }
                    IRUtils::forEachSourceOperand(*inst, [&](Operand*& op) {
                        if (op && op->getType() == OperandType::UNDEF) l.direct.unstable = true;
                    });
                    if (auto* load = dynamic_cast<LoadInst*>(inst))
                    {
                        addAccess(l.direct.reads, load->ptr, *l.aa, l.params);
                        // Do not certify local-memory functions as deterministic
                        // without definite-initialization analysis.
                        if (l.aa->describe(load->ptr).kind == BaseKind::Local || load->dt == DataType::PTR)
                            l.direct.unstable = true;
                    }
                    else if (auto* store = dynamic_cast<StoreInst*>(inst))
                    {
                        addAccess(l.direct.writes, store->ptr, *l.aa, l.params);
                        // Pointer escape is outside the SysY model; reject it.
                        if (store->dt == DataType::PTR) l.direct = unknownEffects();
                    }
                    else if (dynamic_cast<AllocaInst*>(inst)) l.direct.unstable = true;
                    else if (auto* call = dynamic_cast<CallInst*>(inst)) l.calls.push_back(call);
                }
            }
            return l;
        }

        bool touches(const MemoryEffects& effect, const CallInst& call,
                     MemoryLocation location, const AliasAnalysis& aa)
        {
            if (effect.unknown || !location.ptr) return true;
            for (const auto& name : effect.globals)
                if (aa.queryAlias({getGlobalOperand(name), 0}, location) != AliasResult::NoAlias) return true;
            for (size_t i : effect.parameters)
            {
                if (i >= call.args.size() || call.args[i].first != DataType::PTR || !call.args[i].second)
                    return true;
                if (aa.queryAlias({call.args[i].second, 0}, location) != AliasResult::NoAlias) return true;
            }
            return false;
        }
    }

    FunctionEffects::FunctionEffects(Module& module)
    {
        std::map<std::string, LocalInfo> locals;
        std::map<std::string, std::set<std::string>> callers;
        for (Function* f : module.functions)
            if (f && f->funcDef) definitions.emplace(f->funcDef->funcName, f);
        std::queue<std::string> work;
        std::set<std::string> queued;
        for (auto& [name, f] : definitions)
        {
            auto local = scan(*f);
            summaries.emplace(name, local.direct);
            for (CallInst* c : local.calls) callers[c->funcName].insert(name);
            locals.emplace(name, std::move(local));
            work.push(name); queued.insert(name);
        }
        // Monotone finite sets: recursive SCCs converge, including when the
        // callee is encountered after its caller in module order.
        while (!work.empty())
        {
            std::string name = work.front(); work.pop(); queued.erase(name);
            const LocalInfo& l = locals.at(name);
            FunctionEffectSummary next = l.direct;
            for (CallInst* c : l.calls)
            {
                const auto effect = callSummary(*c);
                translate(next.reads, effect.reads, *c, *l.aa, l.params);
                translate(next.writes, effect.writes, *c, *l.aa, l.params);
                next.observable = next.observable || effect.observable;
                next.unstable = next.unstable || effect.unstable;
            }
            if (next == summaries.at(name)) continue;
            summaries.at(name) = std::move(next);
            for (const auto& caller : callers[name])
                if (queued.insert(caller).second) work.push(caller);
        }
    }

    FunctionEffectSummary FunctionEffects::getSummary(const std::string& name) const
    {
        auto it = summaries.find(name);
        return it == summaries.end() ? unknownEffects() : it->second;
    }

    FunctionEffectSummary FunctionEffects::callSummary(const CallInst& call) const
    {
        auto it = definitions.find(call.funcName);
        if (it == definitions.end()) return externalEffects(call);
        if (!signature(call, *it->second->funcDef)) return unknownEffects();
        return getSummary(call.funcName);
    }

    bool FunctionEffects::canReuseCall(const CallInst& call) const
    {
        if (!scalar(call.retType) || !call.res || call.res->getType() != OperandType::REG ||
            !callSummary(call).isPure()) return false;
        for (const auto& [type, op] : call.args)
            if (!scalar(type) || !op || op->getType() == OperandType::UNDEF) return false;
        return true;
    }

    ModRefResult FunctionEffects::queryCallModRef(const CallInst& call, MemoryLocation location,
                                                 const AliasAnalysis& callerAA) const
    {
        const auto effect = callSummary(call);
        const bool r = touches(effect.reads, call, location, callerAA);
        const bool w = touches(effect.writes, call, location, callerAA);
        return r ? (w ? ModRefResult::ModRef : ModRefResult::Ref)
                 : (w ? ModRefResult::Mod : ModRefResult::NoModRef);
    }
}
