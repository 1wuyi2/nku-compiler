#include <middleend/pass/gcm.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/analysis/cfg.h>
#include <middleend/pass/analysis/dominfo.h>
#include <middleend/pass/ir_utils.h>
#include <middleend/pass/scalar_expr.h>
#include <debug.h>
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <vector>

namespace ME
{
    namespace
    {
        using ScheduleMap = std::map<Instruction*, size_t>;

        std::vector<size_t> computeDomDepth(
            size_t entryId, const std::vector<std::vector<int>>& domTree, size_t slotCount)
        {
            std::vector<size_t>         depth(slotCount, 0);
            std::function<void(size_t)> visit = [&](size_t blockId) {
                if (blockId >= domTree.size()) ERROR("GCM block %zu is outside the dominator tree", blockId);
                for (int child : domTree[blockId])
                {
                    if (child < 0) ERROR("GCM encountered a negative dominator-tree block ID");
                    const size_t childId = static_cast<size_t>(child);
                    if (childId >= depth.size()) ERROR("GCM dominator-tree child %zu is out of range", childId);
                    depth[childId] = depth[blockId] + 1;
                    visit(childId);
                }
            };
            visit(entryId);
            return depth;
        }

        std::vector<size_t> computeLoopDepth(Analysis::CFG& cfg, Analysis::DomInfo& dom)
        {
            std::vector<size_t>                loopDepth(cfg.G_id.size(), 0);
            std::map<size_t, std::set<size_t>> naturalLoops;

            for (const auto& [tail, block] : cfg.id2block)
            {
                (void)block;
                for (size_t header : cfg.G_id[tail])
                {
                    if (!dom.dominates(header, tail)) continue;

                    auto& nodes = naturalLoops[header];
                    nodes.insert(header);
                    if (!nodes.insert(tail).second && tail == header) continue;

                    std::vector<size_t> worklist;
                    if (tail != header) worklist.push_back(tail);
                    while (!worklist.empty())
                    {
                        const size_t node = worklist.back();
                        worklist.pop_back();
                        for (size_t predecessor : cfg.invG_id[node])
                        {
                            if (nodes.insert(predecessor).second && predecessor != header)
                                worklist.push_back(predecessor);
                        }
                    }
                }
            }

            for (const auto& [header, nodes] : naturalLoops)
            {
                (void)header;
                for (size_t node : nodes)
                {
                    if (node >= loopDepth.size()) ERROR("Natural loop contains invalid block %zu", node);
                    ++loopDepth[node];
                }
            }
            return loopDepth;
        }

        size_t nearestCommonDominator(
            size_t lhs, size_t rhs, const std::vector<int>& idom, const std::vector<size_t>& domDepth)
        {
            while (domDepth[lhs] > domDepth[rhs])
            {
                if (lhs >= idom.size() || idom[lhs] < 0) ERROR("GCM cannot find LCA for block %zu", lhs);
                lhs = static_cast<size_t>(idom[lhs]);
            }
            while (domDepth[rhs] > domDepth[lhs])
            {
                if (rhs >= idom.size() || idom[rhs] < 0) ERROR("GCM cannot find LCA for block %zu", rhs);
                rhs = static_cast<size_t>(idom[rhs]);
            }
            while (lhs != rhs)
            {
                if (lhs >= idom.size() || rhs >= idom.size() || idom[lhs] < 0 || idom[rhs] < 0)
                    ERROR("GCM cannot find a common dominator");
                lhs = static_cast<size_t>(idom[lhs]);
                rhs = static_cast<size_t>(idom[rhs]);
            }
            return lhs;
        }

        bool instructionUsesRegister(Instruction& inst, size_t reg)
        {
            if (dynamic_cast<PhiInst*>(&inst)) return false;
            bool found = false;
            IRUtils::forEachSourceOperand(inst, [&](Operand*& operand) {
                if (operand && operand->getType() == OperandType::REG && operand->getRegNum() == reg) found = true;
            });
            return found;
        }

        std::map<Instruction*, size_t> buildInstructionOrder(Function& function)
        {
            std::map<Instruction*, size_t> order;
            for (const auto& [blockId, block] : function.blocks)
            {
                (void)blockId;
                for (size_t index = 0; index < block->insts.size(); ++index) order[block->insts[index]] = index;
            }
            return order;
        }
    }  // namespace

    void GCMPass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;

        Analysis::CFG*     cfg       = Analysis::AM.get<Analysis::CFG>(function);
        Analysis::DomInfo* dom       = Analysis::AM.get<Analysis::DomInfo>(function);
        const auto&        domTree   = dom->getDomTree();
        const auto&        idom      = dom->getImmDom();
        const size_t       entryId   = function.blocks.begin()->first;
        const size_t       slotCount = cfg->G_id.size();

        std::vector<size_t>          domDepth          = computeDomDepth(entryId, domTree, slotCount);
        std::vector<size_t>          loopDepth         = computeLoopDepth(*cfg, *dom);
        IRUtils::DefMap              definitions       = IRUtils::buildDefMap(function);
        IRUtils::UseSiteMap          uses              = IRUtils::buildUseSiteMap(function);
        IRUtils::InstructionBlockMap originalLocations = IRUtils::buildInstructionBlockMap(function);

        std::set<Instruction*> candidates;
        for (const auto& [inst, blockId] : originalLocations)
        {
            (void)blockId;
            if (ScalarExpr::isSafelyMovableScalar(*inst)) candidates.insert(inst);
        }
        if (candidates.empty()) return;

        ScheduleMap                         earlySchedule;
        std::map<Instruction*, int>         earlyState;
        std::vector<Instruction*>           dependencyOrder;
        std::function<size_t(Instruction*)> scheduleEarly = [&](Instruction* inst) -> size_t {
            if (!candidates.count(inst)) return originalLocations.at(inst);
            if (earlyState[inst] == 2) return earlySchedule.at(inst);
            if (earlyState[inst] == 1) ERROR("GCM found a cycle among movable scalar instructions");
            earlyState[inst] = 1;

            size_t earliest = entryId;
            IRUtils::forEachSourceOperand(*inst, [&](Operand*& operand) {
                if (!operand || operand->getType() != OperandType::REG) return;
                auto defIt = definitions.find(operand->getRegNum());
                if (defIt == definitions.end()) return;  // 函数参数。
                Instruction* definition = defIt->second;
                size_t       definitionBlock =
                    candidates.count(definition) ? scheduleEarly(definition) : originalLocations.at(definition);
                if (domDepth[definitionBlock] > domDepth[earliest]) earliest = definitionBlock;
            });

            earlySchedule[inst] = earliest;
            earlyState[inst]    = 2;
            dependencyOrder.push_back(inst);
            return earliest;
        };
        for (Instruction* inst : candidates) scheduleEarly(inst);

        ScheduleMap                         lateSchedule;
        std::map<Instruction*, int>         lateState;
        std::function<size_t(Instruction*)> scheduleLate = [&](Instruction* inst) -> size_t {
            if (lateState[inst] == 2) return lateSchedule.at(inst);
            if (lateState[inst] == 1) ERROR("GCM found a cycle among movable instruction uses");
            lateState[inst] = 1;

            Operand* result = IRUtils::getResultOperand(*inst);
            if (!result || result->getType() != OperandType::REG)
                ERROR("Movable GCM instruction has no register result");

            bool   hasUse = false;
            size_t latest = earlySchedule.at(inst);
            auto   useIt  = uses.find(result->getRegNum());
            if (useIt != uses.end())
            {
                for (const IRUtils::UseSite& use : useIt->second)
                {
                    size_t useBlock = use.blockId;
                    if (!use.isPhiEdge && candidates.count(use.user)) useBlock = scheduleLate(use.user);
                    if (!hasUse)
                    {
                        latest = useBlock;
                        hasUse = true;
                    }
                    else
                        latest = nearestCommonDominator(latest, useBlock, idom, domDepth);
                }
            }

            const size_t earliest = earlySchedule.at(inst);
            if (!dom->dominates(earliest, latest))
                ERROR("GCM earliest block %zu does not dominate latest block %zu", earliest, latest);

            size_t selected = latest;
            size_t cursor   = latest;
            while (true)
            {
                if (loopDepth[cursor] < loopDepth[selected]) selected = cursor;
                if (cursor == earliest) break;
                if (cursor >= idom.size() || idom[cursor] < 0)
                    ERROR("GCM scheduling path does not reach earliest block %zu", earliest);
                cursor = static_cast<size_t>(idom[cursor]);
            }

            lateSchedule[inst] = selected;
            lateState[inst]    = 2;
            return selected;
        };
        for (Instruction* inst : candidates) scheduleLate(inst);

        std::set<Instruction*> moving;
        for (Instruction* inst : candidates)
            if (lateSchedule.at(inst) != originalLocations.at(inst)) moving.insert(inst);
        if (moving.empty()) return;

        // 先仅摘下指针，不释放对象；之后按逆依赖顺序插入目标块。
        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            for (auto it = block->insts.begin(); it != block->insts.end();)
            {
                if (moving.count(*it))
                    it = block->insts.erase(it);
                else
                    ++it;
            }
        }

        IRUtils::InstructionBlockMap currentLocations = originalLocations;
        // 逆依赖顺序插入：先让用户靠近固定使用点，再把操作数定义逐层插到用户之前。
        for (auto orderIt = dependencyOrder.rbegin(); orderIt != dependencyOrder.rend(); ++orderIt)
        {
            Instruction* inst = *orderIt;
            if (!moving.count(inst)) continue;
            const size_t targetId = lateSchedule.at(inst);
            Block*       target   = function.getBlock(targetId);
            if (!target) ERROR("GCM target block %zu does not exist", targetId);

            size_t lowerBound = 0;
            while (lowerBound < target->insts.size() && dynamic_cast<PhiInst*>(target->insts[lowerBound])) ++lowerBound;

            IRUtils::forEachSourceOperand(*inst, [&](Operand*& operand) {
                if (!operand || operand->getType() != OperandType::REG) return;
                auto defIt = definitions.find(operand->getRegNum());
                if (defIt == definitions.end()) return;
                Instruction* definition = defIt->second;
                auto         position   = std::find(target->insts.begin(), target->insts.end(), definition);
                if (position == target->insts.end())
                {
                    // 移动中的定义稍后插入；固定定义若属于本块则必须已存在。
                    if (!moving.count(definition) && currentLocations.at(definition) == targetId)
                        ERROR("GCM fixed source definition is missing from target block %zu", targetId);
                    return;
                }
                lowerBound =
                    std::max(lowerBound, static_cast<size_t>(std::distance(target->insts.begin(), position)) + 1);
            });

            Operand* result = IRUtils::getResultOperand(*inst);
            if (!result || result->getType() != OperandType::REG) ERROR("GCM moved instruction has no result");
            const size_t resultReg  = result->getRegNum();
            size_t       upperBound = target->insts.size();
            for (size_t index = 0; index < target->insts.size(); ++index)
            {
                Instruction* existing = target->insts[index];
                if (existing->isTerminator() || instructionUsesRegister(*existing, resultReg))
                    upperBound = std::min(upperBound, index);
            }
            auto useIt = uses.find(resultReg);
            if (useIt != uses.end())
                for (const IRUtils::UseSite& use : useIt->second)
                    if (use.isPhiEdge && use.predecessor == targetId)
                        for (size_t index = 0; index < target->insts.size(); ++index)
                            if (target->insts[index]->isTerminator()) upperBound = std::min(upperBound, index);

            if (lowerBound > upperBound)
                ERROR("GCM cannot place '%s' in block %zu: lower bound %zu exceeds upper bound %zu",
                    inst->toString().c_str(),
                    targetId,
                    lowerBound,
                    upperBound);
            target->insts.insert(target->insts.begin() + static_cast<std::ptrdiff_t>(upperBound), inst);
            currentLocations[inst] = targetId;
        }

        // 严格验证每条移动指令的操作数定义，以及其结果的普通使用和 Phi 边使用。
        currentLocations                     = IRUtils::buildInstructionBlockMap(function);
        std::map<Instruction*, size_t> order = buildInstructionOrder(function);
        for (Instruction* inst : moving)
        {
            const size_t definitionBlock = currentLocations.at(inst);
            IRUtils::forEachSourceOperand(*inst, [&](Operand*& operand) {
                if (!operand || operand->getType() != OperandType::REG) return;
                auto defIt = definitions.find(operand->getRegNum());
                if (defIt == definitions.end()) return;
                Instruction* source      = defIt->second;
                const size_t sourceBlock = currentLocations.at(source);
                if (!dom->dominates(sourceBlock, definitionBlock))
                    ERROR("GCM moved an instruction above a non-dominating operand definition");
                if (sourceBlock == definitionBlock && order.at(source) >= order.at(inst))
                    ERROR("GCM moved an instruction before its operand definition");
            });

            Operand* result = IRUtils::getResultOperand(*inst);
            auto     useIt  = uses.find(result->getRegNum());
            if (useIt == uses.end()) continue;
            for (const IRUtils::UseSite& use : useIt->second)
            {
                if (!use.isPhiEdge)
                {
                    const size_t useBlock = currentLocations.at(use.user);
                    if (!dom->dominates(definitionBlock, useBlock))
                        ERROR("GCM result definition does not dominate an ordinary use");
                    if (definitionBlock == useBlock && order.at(inst) >= order.at(use.user))
                        ERROR("GCM result definition occurs after an ordinary use");
                    continue;
                }

                auto phiLocation = currentLocations.find(use.user);
                if (phiLocation == currentLocations.end()) ERROR("GCM Phi use has no containing block");
                const size_t phiBlock = phiLocation->second;
                if (phiBlock >= cfg->invG_id.size() ||
                    std::find(cfg->invG_id[phiBlock].begin(), cfg->invG_id[phiBlock].end(), use.predecessor) ==
                        cfg->invG_id[phiBlock].end())
                    ERROR("GCM Phi incoming label is not a CFG predecessor");
                if (!dom->dominates(definitionBlock, use.predecessor))
                    ERROR("GCM result definition does not dominate its Phi incoming edge");
            }
        }

        Analysis::AM.invalidate(function);
    }
}  // namespace ME
