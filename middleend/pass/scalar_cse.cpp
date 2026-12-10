#include <middleend/pass/scalar_cse.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/analysis/dominfo.h>
#include <middleend/pass/ir_utils.h>
#include <middleend/pass/scalar_expr.h>
#include <middleend/module/ir_instruction.h>
#include <debug.h>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

namespace ME
{
    void ScalarCSEPass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;

        Analysis::DomInfo* dom     = Analysis::AM.get<Analysis::DomInfo>(function);
        const auto&        domTree = dom->getDomTree();
        const size_t       entryId = function.blocks.begin()->first;

        using AvailableMap =
            std::unordered_map<ScalarExpr::ExpressionKey, std::vector<Operand*>, ScalarExpr::ExpressionKeyHash>;
        AvailableMap            available;
        IRUtils::ReplacementMap replacements;
        IRUtils::InstructionSet instructionsToDelete;

        std::function<void(size_t)> visitBlock = [&](size_t blockId) {
            Block* block = function.getBlock(blockId);
            if (!block) ERROR("Scalar CSE dominator-tree block %zu does not exist", blockId);

            std::vector<ScalarExpr::ExpressionKey> introduced;
            for (Instruction* inst : block->insts)
            {
                std::optional<ScalarExpr::ExpressionKey> key = ScalarExpr::makeExpressionKey(*inst, [&](Operand* op) {
                    return ScalarExpr::makeSemanticOperandKey(IRUtils::resolveReplacement(op, replacements));
                });
                if (!key) continue;

                Operand* result = IRUtils::getResultOperand(*inst);
                if (!result || result->getType() != OperandType::REG) continue;

                auto found = available.find(*key);
                if (found != available.end() && !found->second.empty())
                {
                    replacements[result->getRegNum()] = found->second.back();
                    instructionsToDelete.insert(inst);
                    continue;
                }

                available[*key].push_back(result);
                introduced.push_back(*key);
            }

            if (blockId >= domTree.size()) ERROR("Scalar CSE block %zu is outside the dominator tree", blockId);
            for (int child : domTree[blockId])
            {
                if (child < 0) ERROR("Scalar CSE encountered a negative dominator-tree block ID");
                visitBlock(static_cast<size_t>(child));
            }

            for (auto it = introduced.rbegin(); it != introduced.rend(); ++it)
            {
                auto availableIt = available.find(*it);
                if (availableIt == available.end() || availableIt->second.empty())
                    ERROR("Scalar CSE expression scope stack is inconsistent");
                availableIt->second.pop_back();
                if (availableIt->second.empty()) available.erase(availableIt);
            }
        };
        visitBlock(entryId);

        if (instructionsToDelete.empty()) return;
        IRUtils::replaceAllSourceOperands(function, replacements, instructionsToDelete);
        IRUtils::eraseInstructions(function, instructionsToDelete);
        Analysis::AM.invalidate(function);
    }
}  // namespace ME
