#include <middleend/pass/gvn.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/analysis/dominfo.h>
#include <middleend/pass/ir_utils.h>
#include <middleend/pass/scalar_expr.h>
#include <debug.h>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

namespace ME
{
    namespace
    {
        using ValueNumber = size_t;

        struct Representative
        {
            Operand* operand = nullptr;
            size_t   blockId = 0;
        };
    }  // namespace

    void GVNPass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;

        Analysis::DomInfo* dom     = Analysis::AM.get<Analysis::DomInfo>(function);
        const auto&        domTree = dom->getDomTree();
        const size_t       entryId = function.blocks.begin()->first;

        ValueNumber                                                                               nextValueNumber = 1;
        std::unordered_map<ScalarExpr::OperandKey, ValueNumber, ScalarExpr::OperandKeyHash>       atomicValues;
        std::unordered_map<size_t, ValueNumber>                                                   registerValues;
        std::unordered_map<ScalarExpr::ExpressionKey, ValueNumber, ScalarExpr::ExpressionKeyHash> expressionValues;
        std::unordered_map<ValueNumber, std::vector<Representative>>                              representatives;
        IRUtils::ReplacementMap                                                                   replacements;
        IRUtils::InstructionSet                                                                   instructionsToDelete;

        auto newValueNumber = [&]() { return nextValueNumber++; };

        auto numberAtomicOperand = [&](Operand* operand) -> std::optional<ValueNumber> {
            operand = IRUtils::resolveReplacement(operand, replacements);
            if (!operand || operand->getType() == OperandType::UNDEF) return std::nullopt;

            if (operand->getType() == OperandType::REG)
            {
                const size_t reg = operand->getRegNum();
                auto         it  = registerValues.find(reg);
                if (it != registerValues.end()) return it->second;

                // 参数、Phi 回边以及尚未访问的定义先作为独立原子值。其编号不会被错误地
                // 当作另一个表达式；这使循环 Phi 的处理保持保守且确定。
                ValueNumber number  = newValueNumber();
                registerValues[reg] = number;
                return number;
            }

            std::optional<ScalarExpr::OperandKey> key = ScalarExpr::makeSemanticOperandKey(operand);
            if (!key) return std::nullopt;
            auto [it, inserted] = atomicValues.emplace(*key, 0);
            if (inserted) it->second = newValueNumber();
            return it->second;
        };

        // 参数没有普通指令定义，显式赋予互不相同的原子 Value Number。
        if (function.funcDef)
        {
            for (const auto& [type, operand] : function.funcDef->argRegs)
            {
                (void)type;
                if (!operand || operand->getType() != OperandType::REG) continue;
                registerValues.emplace(operand->getRegNum(), newValueNumber());
            }
        }

        std::function<void(size_t)> visitBlock = [&](size_t blockId) {
            Block* block = function.getBlock(blockId);
            if (!block) ERROR("GVN dominator-tree block %zu does not exist", blockId);

            for (Instruction* inst : block->insts)
            {
                Operand* result = IRUtils::getResultOperand(*inst);
                if (!result || result->getType() != OperandType::REG) continue;
                const size_t resultReg = result->getRegNum();

                // Phi 的值由控制流边共同决定。循环 Phi 可能形成编号环，因此本阶段把每个
                // Phi 结果作为独立原子值，而不进行不可靠的单遍结构合并。
                if (dynamic_cast<PhiInst*>(inst))
                {
                    if (!registerValues.count(resultReg)) registerValues[resultReg] = newValueNumber();
                    continue;
                }

                std::optional<ScalarExpr::ExpressionKey> key =
                    ScalarExpr::makeExpressionKey(*inst, [&](Operand* op) -> std::optional<ScalarExpr::OperandKey> {
                        std::optional<ValueNumber> number = numberAtomicOperand(op);
                        if (!number) return std::nullopt;
                        ScalarExpr::OperandKey valueKey;
                        valueKey.type    = OperandType::REG;
                        valueKey.payload = *number;
                        return valueKey;
                    });

                if (!key)
                {
                    if (!registerValues.count(resultReg)) registerValues[resultReg] = newValueNumber();
                    continue;
                }

                auto [valueIt, inserted] = expressionValues.emplace(*key, 0);
                if (inserted) valueIt->second = newValueNumber();
                const ValueNumber valueNumber = valueIt->second;
                registerValues[resultReg]     = valueNumber;

                Operand* dominatingRepresentative = nullptr;
                auto&    candidates               = representatives[valueNumber];
                for (auto it = candidates.rbegin(); it != candidates.rend(); ++it)
                {
                    if (it->blockId == blockId || dom->dominates(it->blockId, blockId))
                    {
                        dominatingRepresentative = it->operand;
                        break;
                    }
                }

                // Value Number 等价只描述语义；只有代表定义实际支配当前位置时才替换。
                if (dominatingRepresentative)
                {
                    replacements[resultReg] = dominatingRepresentative;
                    instructionsToDelete.insert(inst);
                }
                else
                    candidates.push_back({result, blockId});
            }

            if (blockId >= domTree.size()) ERROR("GVN block %zu is outside the dominator tree", blockId);
            for (int child : domTree[blockId])
            {
                if (child < 0) ERROR("GVN encountered a negative dominator-tree block ID");
                visitBlock(static_cast<size_t>(child));
            }
        };
        visitBlock(entryId);

        if (instructionsToDelete.empty()) return;
        IRUtils::replaceAllSourceOperands(function, replacements, instructionsToDelete);
        IRUtils::eraseInstructions(function, instructionsToDelete);
        Analysis::AM.invalidate(function);
    }
}  // namespace ME
