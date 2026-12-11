#include <middleend/pass/tco_transform.h>
#include <middleend/pass/tco.h>
#include <middleend/pass/ir_utils.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <algorithm>

namespace ME
{
    void TCOPass::runOnFunction(Function& function)
    {
        const auto analysis = TCO::analyze(function);
        if (!analysis.eligible || analysis.sites.empty()) return;

        Block* entry = function.blocks.begin()->second;
        const size_t entryId = entry->blockId;
        // Preserve the smallest block ID as the actual function entry.
        // The old entry had no predecessors and no Phi instructions.
        Block* header = function.createBlock();
        Operand* entryLabel = getLabelOperand(entryId);
        Operand* headerLabel = getLabelOperand(header->blockId);
        header->insts.swap(entry->insts);
        entry->insertBack(new BrUncondInst(headerLabel));

        // All old outgoing edges of entry now originate in header.
        for (auto& [id, block] : function.blocks)
        {
            (void)id;
            for (Instruction* inst : block->insts)
            {
                auto* phi = dynamic_cast<PhiInst*>(inst);
                if (!phi) continue;
                auto it = phi->incomingVals.find(entryLabel);
                if (it == phi->incomingVals.end()) continue;
                Operand* value = it->second;
                phi->incomingVals.erase(it);
                phi->addIncoming(value, headerLabel);
            }
        }

        IRUtils::ReplacementMap replacements;
        std::vector<PhiInst*> params;
        for (const auto& [type, arg] : function.funcDef->argRegs)
        {
            auto* phi = new PhiInst(type, getRegOperand(function.getNewRegId()));
            replacements.emplace(arg->getRegNum(), phi->res);
            params.push_back(phi);
        }
        // Rewrite old body uses first, including recursive actual arguments
        // and existing Phi incoming values. New Phi entry inputs must not be rewritten.
        IRUtils::replaceAllSourceOperands(function, replacements, {});
        for (size_t i = 0; i < params.size(); ++i)
            params[i]->addIncoming(function.funcDef->argRegs[i].second, entryLabel);
        for (auto it = params.rbegin(); it != params.rend(); ++it)
            header->insertFront(*it);

        for (const auto& site : analysis.sites)
        {
            // Instructions retain their addresses when the entry deque is moved.
            Block* block = site.block == entry ? header : site.block;
            Operand* backLabel = getLabelOperand(block->blockId);
            for (size_t i = 0; i < params.size(); ++i)
                params[i]->addIncoming(site.call->args[i].second, backLabel);
            // Capture all actual arguments before destroying the call. Phi nodes
            // read values simultaneously along the same predecessor edge.
            block->insts.pop_back();
            block->insts.pop_back();
            delete site.ret;
            delete site.call;
            block->insertBack(new BrUncondInst(headerLabel));
        }
        Analysis::AM.invalidate(function);
    }
}
