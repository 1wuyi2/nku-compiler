#include <middleend/pass/eliminate_unreachable.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/analysis/cfg.h>
#include <middleend/module/ir_instruction.h>
#include <debug.h>
#include <iterator>
#include <queue>
#include <vector>

namespace ME
{
    void EliminateUnreachablePass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;

        if (removeInstructionsAfterTerminator(function)) Analysis::AM.invalidate(function);

        Analysis::CFG* cfg          = Analysis::AM.get<Analysis::CFG>(function);
        const size_t   entryBlockId = function.blocks.begin()->first;

        std::vector<bool>  reachable(cfg->G_id.size(), false);
        std::queue<size_t> worklist;
        reachable[entryBlockId] = true;
        worklist.push(entryBlockId);

        while (!worklist.empty())
        {
            const size_t blockId = worklist.front();
            worklist.pop();

            for (size_t successorId : cfg->G_id[blockId])
            {
                if (reachable[successorId]) continue;
                reachable[successorId] = true;
                worklist.push(successorId);
            }
        }

        std::set<size_t> deadBlockIds;
        for (const auto& [blockId, block] : function.blocks)
        {
            (void)block;
            if (blockId >= reachable.size() || !reachable[blockId]) deadBlockIds.insert(blockId);
        }

        if (deadBlockIds.empty()) return;

        removeDeadPhiIncoming(function, deadBlockIds);
        deleteDeadBlocks(function, deadBlockIds);
        Analysis::AM.invalidate(function);
    }

    bool EliminateUnreachablePass::removeInstructionsAfterTerminator(Function& function)
    {
        bool changed = false;
        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            auto terminator = block->insts.end();
            for (auto it = block->insts.begin(); it != block->insts.end(); ++it)
            {
                if (!(*it)->isTerminator()) continue;
                terminator = it;
                break;
            }

            if (terminator == block->insts.end()) continue;

            auto it = std::next(terminator);
            while (it != block->insts.end())
            {
                delete *it;
                it      = block->insts.erase(it);
                changed = true;
            }
        }
        return changed;
    }

    void EliminateUnreachablePass::removeDeadPhiIncoming(Function& function, const std::set<size_t>& deadBlockIds)
    {
        for (auto& [blockId, block] : function.blocks)
        {
            if (deadBlockIds.count(blockId)) continue;

            for (Instruction* inst : block->insts)
            {
                if (inst->opcode != Operator::PHI) continue;
                auto* phi = static_cast<PhiInst*>(inst);

                for (auto it = phi->incomingVals.begin(); it != phi->incomingVals.end();)
                {
                    Operand* label = it->first;
                    if (!label || label->getType() != OperandType::LABEL)
                        ERROR("Phi instruction in block %zu has a non-label incoming block", blockId);

                    const size_t incomingBlockId = static_cast<LabelOperand*>(label)->lnum;
                    if (deadBlockIds.count(incomingBlockId))
                        it = phi->incomingVals.erase(it);
                    else
                        ++it;
                }
            }
        }
    }

    void EliminateUnreachablePass::deleteDeadBlocks(Function& function, const std::set<size_t>& deadBlockIds)
    {
        for (auto it = function.blocks.begin(); it != function.blocks.end();)
        {
            if (!deadBlockIds.count(it->first))
            {
                ++it;
                continue;
            }

            delete it->second;
            it = function.blocks.erase(it);
        }
    }
}  // namespace ME
