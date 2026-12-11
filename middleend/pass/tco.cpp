#include <middleend/pass/tco.h>
#include <middleend/pass/analysis/cfg.h>
#include <middleend/pass/ir_utils.h>
#include <queue>
#include <set>

namespace ME::TCO
{
    namespace
    {
        bool scalar(DataType type)
        {
            return type == DataType::I32 || type == DataType::F32;
        }

        bool isRegister(Operand* operand)
        {
            return operand && operand->getType() == OperandType::REG;
        }

        bool stackSensitive(const CallInst& call)
        {
            const auto& n = call.funcName;
            return n.compare(0, 10, "llvm.stack") == 0 ||
                   n.compare(0, 17, "llvm.frameaddress") == 0 ||
                   n.compare(0, 18, "llvm.returnaddress") == 0 ||
                   n.compare(0, 16, "llvm.localescape") == 0 ||
                   n.compare(0, 17, "llvm.localrecover") == 0;
        }

        Result reject(const char* reason)
        {
            return {false, reason, {}};
        }

        bool sameSignature(const FuncDefInst& def, const CallInst& call)
        {
            if (call.funcName != def.funcName || call.retType != def.retType ||
                call.args.size() != def.argRegs.size()) return false;
            for (size_t i = 0; i < call.args.size(); ++i)
                if (call.args[i].first != def.argRegs[i].first || !call.args[i].second) return false;
            return true;
        }
    }

    Result analyze(Function& function)
    {
        if (!function.funcDef || function.blocks.empty()) return reject("missing function body");
        const auto& def = *function.funcDef;
        if (!scalar(def.retType) && def.retType != DataType::VOID)
            return reject("unsupported return type");
        std::set<size_t> params;
        for (const auto& [type, arg] : def.argRegs)
            if (!scalar(type) || !isRegister(arg) || !params.insert(arg->getRegNum()).second)
                return reject("unsupported parameter type or register");

        // Require clean basic blocks. Reject residual stack allocations even
        // when they are scalar: mem2reg did not prove them promotable.
        for (const auto& [id, block] : function.blocks)
        {
            (void)id;
            if (!block || block->insts.empty() || !block->insts.back()->isTerminator())
                return reject("malformed basic block");
            for (size_t i = 0; i < block->insts.size(); ++i)
            {
                Instruction* inst = block->insts[i];
                if (inst->isTerminator() && i + 1 != block->insts.size())
                    return reject("instruction after terminator");
                if (dynamic_cast<AllocaInst*>(inst)) return reject("residual stack allocation");
                if (auto* call = dynamic_cast<CallInst*>(inst); call && stackSensitive(*call))
                    return reject("stack-sensitive intrinsic");
            }
        }

        const size_t entry = function.blocks.begin()->first;
        for (auto* inst : function.blocks.begin()->second->insts)
            if (dynamic_cast<PhiInst*>(inst)) return reject("entry phi not supported");

        // Local CFG: no cached analysis is changed by this read-only pass.
        Analysis::CFG cfg;
        cfg.build(function);
        if (!cfg.invG_id[entry].empty()) return reject("entry has a predecessor");
        std::set<size_t> reachable{entry};
        std::queue<size_t> work;
        work.push(entry);
        while (!work.empty())
        {
            const size_t id = work.front(); work.pop();
            for (size_t next : cfg.G_id[id])
                if (reachable.insert(next).second) work.push(next);
        }
        const auto counts = IRUtils::buildUseCountMap(function);
        Result result{true, "", {}};
        for (const auto& [id, block] : function.blocks)
        {
            if (!reachable.count(id) || block->insts.size() < 2) continue;
            auto* ret = dynamic_cast<RetInst*>(block->insts.back());
            auto* call = dynamic_cast<CallInst*>(block->insts[block->insts.size() - 2]);
            if (!ret || !call || ret->rt != def.retType || !sameSignature(def, *call)) continue;
            if (def.retType == DataType::VOID)
            {
                if (ret->res || call->res) continue;
            }
            else
            {
                if (!isRegister(ret->res) || !isRegister(call->res) ||
                    ret->res->getRegNum() != call->res->getRegNum()) continue;
                auto it = counts.find(call->res->getRegNum());
                if (it == counts.end() || it->second != 1) continue;
            }
            result.sites.push_back({block, call, ret});
        }
        if (result.sites.empty()) result.reason = "no direct self tail call";
        return result;
    }
}
