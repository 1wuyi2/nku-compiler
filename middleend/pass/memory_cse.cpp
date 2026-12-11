#include <middleend/pass/memory_cse.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/scalar_expr.h>
#include <algorithm>
#include <tuple>

namespace ME
{
    namespace
    {
        using namespace Analysis;
        constexpr size_t MaxMemoryEntries = 128;
        struct MemoryEntry
        {
            MemoryLocation location;
            DataType type;
            Operand* value;
        };
        using CallKey = std::tuple<std::string, DataType,
            std::vector<std::pair<DataType, ScalarExpr::OperandKey>>>;

        bool scalar(DataType type)
        {
            return type == DataType::I32 || type == DataType::F32;
        }
        bool isReg(Operand* op) { return op && op->getType() == OperandType::REG; }
        bool stableScalar(DataType type, Operand* op)
        {
            if (!op || !scalar(type)) return false;
            return isReg(op) || (type == DataType::I32 && op->getType() == OperandType::IMMEI32) ||
                (type == DataType::F32 && op->getType() == OperandType::IMMEF32);
        }
        bool knownLocation(const AliasAnalysis& aa, MemoryLocation loc)
        {
            if (!loc.ptr || !loc.bytes) return false;
            const auto info = aa.describe(loc.ptr);
            return info.kind != BaseKind::Unknown && info.offsetKnown;
        }
        bool mayWrite(ModRefResult r)
        {
            return r == ModRefResult::Mod || r == ModRefResult::ModRef;
        }
        void remember(std::vector<MemoryEntry>& memory, MemoryEntry entry)
        {
            // A bounded cache avoids quadratic behavior on enormous blocks.
            // Eviction can only lose optimization opportunities.
            if (memory.size() >= MaxMemoryEntries) memory.erase(memory.begin());
            memory.push_back(entry);
        }
        std::optional<CallKey> makeCallKey(const CallInst& call,
                                          const IRUtils::ReplacementMap& replacements)
        {
            std::vector<std::pair<DataType, ScalarExpr::OperandKey>> args;
            for (const auto& [type, op] : call.args)
            {
                auto* value = IRUtils::resolveReplacement(op, replacements);
                if (!stableScalar(type, value)) return std::nullopt;
                auto key = ScalarExpr::makeSemanticOperandKey(value);
                if (!key) return std::nullopt;
                args.emplace_back(type, *key);
            }
            return CallKey{call.funcName, call.retType, std::move(args)};
        }
    }

    void MemoryCSEPass::runOnFunction(Function& function, const Analysis::FunctionEffects& effects)
    {
        // Do not mutate IR operands or erase instructions during the scan:
        // AliasAnalysis holds a snapshot of pointer definitions.
        const Analysis::AliasAnalysis aa(function);
        IRUtils::ReplacementMap replacements;
        IRUtils::InstructionSet deletions;
        auto replace = [&](Operand* dest, Operand* value, Instruction* inst) {
            if (!isReg(dest) || !value) return;
            value = IRUtils::resolveReplacement(value, replacements);
            if (isReg(value) && value->getRegNum() == dest->getRegNum()) return;
            replacements.emplace(dest->getRegNum(), value);
            deletions.insert(inst);
        };

        for (auto& [id, block] : function.blocks)
        {
            (void)id;
            // No memory or call facts are carried across control-flow joins.
            std::vector<MemoryEntry> memory;
            std::map<CallKey, Operand*> calls;
            for (Instruction* inst : block->insts)
            {
                if (auto* load = dynamic_cast<LoadInst*>(inst))
                {
                    const MemoryLocation loc{load->ptr, AliasAnalysis::byteWidth(load->dt)};
                    if (!scalar(load->dt) || !isReg(load->res) || !knownLocation(aa, loc)) continue;
                    bool found = false;
                    for (auto it = memory.rbegin(); it != memory.rend(); ++it)
                    {
                        if (it->type != load->dt || aa.queryAlias(loc, it->location) != AliasResult::MustAlias)
                            continue;
                        replace(load->res, it->value, inst);
                        found = true;
                        break;
                    }
                    if (!found) remember(memory, {loc, load->dt, load->res});
                }
                else if (auto* store = dynamic_cast<StoreInst*>(inst))
                {
                    // Invalidate first, including partial overlap and unknown aliases.
                    memory.erase(std::remove_if(memory.begin(), memory.end(), [&](const MemoryEntry& e) {
                        return mayWrite(aa.queryInstModRef(*store, e.location));
                    }), memory.end());
                    const MemoryLocation loc{store->ptr, AliasAnalysis::byteWidth(store->dt)};
                    auto* value = IRUtils::resolveReplacement(store->val, replacements);
                    if (knownLocation(aa, loc) && stableScalar(store->dt, value))
                        remember(memory, {loc, store->dt, value});
                }
                else if (auto* call = dynamic_cast<CallInst*>(inst))
                {
                    memory.erase(std::remove_if(memory.begin(), memory.end(), [&](const MemoryEntry& e) {
                        return mayWrite(effects.queryCallModRef(*call, e.location, aa));
                    }), memory.end());
                    if (!effects.canReuseCall(*call)) continue;
                    auto key = makeCallKey(*call, replacements);
                    if (!key) continue;
                    auto it = calls.find(*key);
                    if (it != calls.end()) replace(call->res, it->second, inst);
                    else calls.emplace(std::move(*key), call->res);
                }
                else
                {
                    // An unrecognized instruction is a conservative memory barrier.
                    memory.erase(std::remove_if(memory.begin(), memory.end(), [&](const MemoryEntry& e) {
                        return mayWrite(aa.queryInstModRef(*inst, e.location));
                    }), memory.end());
                }
            }
        }
        if (deletions.empty()) return;
        IRUtils::replaceAllSourceOperands(function, replacements, deletions);
        IRUtils::eraseInstructions(function, deletions);
        Analysis::AM.invalidate(function);
    }

    void MemoryCSEPass::runOnModule(Module& module)
    {
        // Removing only redundant loads and pure calls cannot introduce new
        // effects; the original summaries remain conservative for this sweep.
        const Analysis::FunctionEffects effects(module);
        for (auto* function : module.functions)
            if (function) runOnFunction(*function, effects);
    }
}
