#include <middleend/pass/analysis/cfg.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/module/ir_function.h>
#include <middleend/module/ir_block.h>
#include <middleend/module/ir_instruction.h>
#include <middleend/module/ir_operand.h>
#include <debug.h>
#include <algorithm>

namespace ME::Analysis
{
    CFG::CFG() { id2block.clear(); }

    void CFG::build(ME::Function& function)
    {
        func = &function;
        id2block.clear();
        G.clear();
        invG.clear();
        G_id.clear();
        invG_id.clear();

        for (auto& [blockId, block] : function.blocks) id2block[blockId] = block;

        if (id2block.empty()) return;

        const size_t maxBlockId = id2block.rbegin()->first;

        G.resize(maxBlockId + 1);
        invG.resize(maxBlockId + 1);
        G_id.resize(maxBlockId + 1);
        invG_id.resize(maxBlockId + 1);

        for (auto& [blockId, block] : id2block)
        {
            Instruction* terminator = nullptr;
            for (Instruction* inst : block->insts)
            {
                if (!inst->isTerminator()) continue;
                terminator = inst;
                break;
            }

            if (!terminator || terminator->opcode == Operator::RET) continue;

            if (terminator->opcode == Operator::BR_COND)
            {
                auto* branch = static_cast<BrCondInst*>(terminator);
                if (!branch->trueTar || !branch->falseTar || branch->trueTar->getType() != OperandType::LABEL ||
                    branch->falseTar->getType() != OperandType::LABEL)
                    ERROR("Conditional branch in block %zu has a non-label target", blockId);

                addEdge(blockId, static_cast<LabelOperand*>(branch->trueTar)->lnum);
                addEdge(blockId, static_cast<LabelOperand*>(branch->falseTar)->lnum);
            }
            else if (terminator->opcode == Operator::BR_UNCOND)
            {
                auto* branch = static_cast<BrUncondInst*>(terminator);
                if (!branch->target || branch->target->getType() != OperandType::LABEL)
                    ERROR("Unconditional branch in block %zu has a non-label target", blockId);

                addEdge(blockId, static_cast<LabelOperand*>(branch->target)->lnum);
            }
            else
                ERROR("Unsupported terminator opcode in block %zu", blockId);
        }
    }

    void CFG::addEdge(size_t sourceId, size_t targetId)
    {
        auto sourceIt = id2block.find(sourceId);
        auto targetIt = id2block.find(targetId);
        if (sourceIt == id2block.end()) ERROR("CFG edge has missing source block %zu", sourceId);
        if (targetIt == id2block.end()) ERROR("Block %zu branches to missing target block %zu", sourceId, targetId);

        auto& successors = G_id[sourceId];
        if (std::find(successors.begin(), successors.end(), targetId) != successors.end()) return;

        successors.push_back(targetId);
        G[sourceId].push_back(targetIt->second);
        invG_id[targetId].push_back(sourceId);
        invG[targetId].push_back(sourceIt->second);
    }

    template <>
    CFG* Manager::get<CFG>(Function& func)
    {
        if (auto* cached = getCached<CFG>(func)) return cached;

        auto* cfg = new CFG();
        cfg->build(func);
        cache<CFG>(func, cfg);
        return cfg;
    }
}  // namespace ME::Analysis
