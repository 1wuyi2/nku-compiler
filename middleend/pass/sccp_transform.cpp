#include <middleend/pass/sccp_transform.h>
#include <middleend/pass/sccp.h>
#include <middleend/pass/ir_utils.h>
#include <middleend/pass/eliminate_unreachable.h>
#include <middleend/pass/dce.h>
#include <middleend/pass/analysis/analysis_manager.h>

namespace ME
{
    namespace
    {
        // Only instructions evaluated by the SCCP solver are eligible for removal.
        // Never erase a call, load, store, allocation or other side effect here.
        bool isFoldableDefinition(Instruction& inst)
        {
            return dynamic_cast<ArithmeticInst*>(&inst) || dynamic_cast<IcmpInst*>(&inst) ||
                   dynamic_cast<FcmpInst*>(&inst) || dynamic_cast<SI2FPInst*>(&inst) ||
                   dynamic_cast<FP2SIInst*>(&inst) || dynamic_cast<ZextInst*>(&inst) ||
                   dynamic_cast<PhiInst*>(&inst);
        }

        void removeIncomingEdge(Function& f, size_t from, size_t to)
        {
            Block* target = f.getBlock(to);
            if (!target) return;
            for (Instruction* inst : target->insts)
                if (auto* phi = dynamic_cast<PhiInst*>(inst))
                    phi->incomingVals.erase(getLabelOperand(from));
        }
    }

    void SCCPPass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;
        // Analysis expects well-formed basic blocks. The pipeline already runs
        // unreachable cleanup; this also makes the pass usable independently.
        EliminateUnreachablePass cleanup;
        cleanup.runOnFunction(function);
        const SCCP::Result result = SCCP::analyze(function);
        IRUtils::ReplacementMap replacements;
        IRUtils::InstructionSet deletions;
        for (auto& [id, block] : function.blocks)
        {
            if (!result.isBlockExecutable(id)) continue;
            for (Instruction* inst : block->insts)
            {
                Operand* dest = IRUtils::getResultOperand(*inst);
                if (!dest || dest->getType() != OperandType::REG || !isFoldableDefinition(*inst)) continue;
                const auto value = result.valueOf(dest->getRegNum());
                if (value.state != SCCP::State::CONSTANT) continue;
                replacements.emplace(dest->getRegNum(), value.constant);
                deletions.insert(inst);
            }
        }

        // Replace all uses, including those in Phi nodes and unreachable blocks.
        // The constants are factory-owned and outlive the erased definitions.
        IRUtils::replaceAllSourceOperands(function, replacements, deletions);
        bool changed = !deletions.empty();
        IRUtils::eraseInstructions(function, deletions);

        for (auto& [id, block] : function.blocks)
        {
            if (!result.isBlockExecutable(id) || block->insts.empty()) continue;
            auto* branch = dynamic_cast<BrCondInst*>(block->insts.back());
            if (!branch) continue;
            const auto value = SCCP::readOperand(branch->cond, [&](Operand* reg) {
                return result.valueOf(reg->getRegNum());
            });
            if (value.state != SCCP::State::CONSTANT || value.constant->getType() != OperandType::IMMEI32)
                continue;
            const int bit = static_cast<ImmeI32Operand*>(value.constant)->value;
            if (bit != 0 && bit != 1) continue;
            Operand* taken = bit ? branch->trueTar : branch->falseTar;
            Operand* untaken = bit ? branch->falseTar : branch->trueTar;
            const size_t kept = static_cast<LabelOperand*>(taken)->lnum;
            const size_t removed = static_cast<LabelOperand*>(untaken)->lnum;
            // Both targets may be identical. In that case the CFG edge survives.
            if (kept != removed) removeIncomingEdge(function, id, removed);
            block->insts.back() = new BrUncondInst(taken);
            delete branch;
            changed = true;
        }

        if (!changed) return;
        // Invalidate before any subsequent analysis accesses the rewritten CFG.
        Analysis::AM.invalidate(function);
        cleanup.runOnFunction(function);
        DCEPass dce;
        dce.runOnFunction(function);
    }
}
