#include <middleend/pass/simple_mem2reg.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/analysis/cfg.h>
#include <middleend/pass/analysis/dominfo.h>
#include <middleend/module/ir_instruction.h>
#include <debug.h>
#include <functional>
#include <map>
#include <queue>
#include <set>
#include <utility>
#include <vector>

namespace ME
{
    namespace
    {
        struct Candidate
        {
            AllocaInst*                                alloca = nullptr;
            std::vector<std::pair<Block*, LoadInst*>>  loads;
            std::vector<std::pair<Block*, StoreInst*>> stores;
            std::set<size_t>                           defBlocks;
            std::set<size_t>                           upwardUseBlocks;
            std::set<size_t>                           liveInBlocks;
            std::map<size_t, PhiInst*>                 insertedPhis;
            Block*                                     accessBlock    = nullptr;
            bool                                       escaped        = false;
            bool                                       multipleBlocks = false;

            void recordAccess(Block* block)
            {
                if (!accessBlock)
                    accessBlock = block;
                else if (accessBlock != block)
                    multipleBlocks = true;
            }
        };

        using CandidateMap   = std::map<size_t, Candidate>;
        using ReplacementMap = std::map<size_t, Operand*>;
        using InstructionSet = std::set<Instruction*>;
        using PhiByBlock     = std::map<size_t, std::vector<std::pair<size_t, PhiInst*>>>;

        Candidate* findCandidate(Operand* operand, CandidateMap& candidates)
        {
            if (!operand || operand->getType() != OperandType::REG) return nullptr;
            auto it = candidates.find(operand->getRegNum());
            return it == candidates.end() ? nullptr : &it->second;
        }

        void markEscaped(Operand* operand, CandidateMap& candidates)
        {
            if (Candidate* candidate = findCandidate(operand, candidates)) candidate->escaped = true;
        }

        void markOtherSourceUses(Instruction* inst, CandidateMap& candidates)
        {
            if (auto* arithmetic = dynamic_cast<ArithmeticInst*>(inst))
            {
                markEscaped(arithmetic->lhs, candidates);
                markEscaped(arithmetic->rhs, candidates);
            }
            else if (auto* compare = dynamic_cast<IcmpInst*>(inst))
            {
                markEscaped(compare->lhs, candidates);
                markEscaped(compare->rhs, candidates);
            }
            else if (auto* compare = dynamic_cast<FcmpInst*>(inst))
            {
                markEscaped(compare->lhs, candidates);
                markEscaped(compare->rhs, candidates);
            }
            else if (auto* alloca = dynamic_cast<AllocaInst*>(inst))
                markEscaped(alloca->dynamicCount, candidates);
            else if (auto* branch = dynamic_cast<BrCondInst*>(inst))
                markEscaped(branch->cond, candidates);
            else if (dynamic_cast<BrUncondInst*>(inst)) {}
            else if (auto* global = dynamic_cast<GlbVarDeclInst*>(inst))
                markEscaped(global->init, candidates);
            else if (auto* call = dynamic_cast<CallInst*>(inst))
            {
                for (auto& [type, argument] : call->args)
                {
                    (void)type;
                    markEscaped(argument, candidates);
                }
            }
            else if (dynamic_cast<FuncDeclInst*>(inst) || dynamic_cast<FuncDefInst*>(inst)) {}
            else if (auto* ret = dynamic_cast<RetInst*>(inst))
                markEscaped(ret->res, candidates);
            else if (auto* gep = dynamic_cast<GEPInst*>(inst))
            {
                markEscaped(gep->basePtr, candidates);
                for (Operand* index : gep->idxs) markEscaped(index, candidates);
            }
            else if (auto* convert = dynamic_cast<FP2SIInst*>(inst))
                markEscaped(convert->src, candidates);
            else if (auto* convert = dynamic_cast<SI2FPInst*>(inst))
                markEscaped(convert->src, candidates);
            else if (auto* convert = dynamic_cast<ZextInst*>(inst))
                markEscaped(convert->src, candidates);
            else if (auto* phi = dynamic_cast<PhiInst*>(inst))
            {
                for (const auto& [label, value] : phi->incomingVals)
                {
                    (void)label;
                    markEscaped(value, candidates);
                }
            }
            else
                ERROR("Mem2Reg encountered an unsupported instruction");
        }

        Operand* resolveReplacement(Operand* operand, const ReplacementMap& replacements)
        {
            std::set<size_t> visited;
            while (operand && operand->getType() == OperandType::REG)
            {
                const size_t reg = operand->getRegNum();
                auto         it  = replacements.find(reg);
                if (it == replacements.end()) break;
                if (!visited.insert(reg).second) ERROR("Cyclic mem2reg replacement for register %zu", reg);
                operand = it->second;
            }
            return operand;
        }

        void replaceOperand(Operand*& operand, const ReplacementMap& replacements)
        {
            operand = resolveReplacement(operand, replacements);
        }

        void replaceSourceOperands(Instruction* inst, const ReplacementMap& replacements)
        {
            if (auto* load = dynamic_cast<LoadInst*>(inst))
                replaceOperand(load->ptr, replacements);
            else if (auto* store = dynamic_cast<StoreInst*>(inst))
            {
                replaceOperand(store->ptr, replacements);
                replaceOperand(store->val, replacements);
            }
            else if (auto* arithmetic = dynamic_cast<ArithmeticInst*>(inst))
            {
                replaceOperand(arithmetic->lhs, replacements);
                replaceOperand(arithmetic->rhs, replacements);
            }
            else if (auto* compare = dynamic_cast<IcmpInst*>(inst))
            {
                replaceOperand(compare->lhs, replacements);
                replaceOperand(compare->rhs, replacements);
            }
            else if (auto* compare = dynamic_cast<FcmpInst*>(inst))
            {
                replaceOperand(compare->lhs, replacements);
                replaceOperand(compare->rhs, replacements);
            }
            else if (auto* alloca = dynamic_cast<AllocaInst*>(inst))
                replaceOperand(alloca->dynamicCount, replacements);
            else if (auto* branch = dynamic_cast<BrCondInst*>(inst))
                replaceOperand(branch->cond, replacements);
            else if (dynamic_cast<BrUncondInst*>(inst)) {}
            else if (auto* global = dynamic_cast<GlbVarDeclInst*>(inst))
                replaceOperand(global->init, replacements);
            else if (auto* call = dynamic_cast<CallInst*>(inst))
            {
                for (auto& [type, argument] : call->args)
                {
                    (void)type;
                    replaceOperand(argument, replacements);
                }
            }
            else if (dynamic_cast<FuncDeclInst*>(inst) || dynamic_cast<FuncDefInst*>(inst)) {}
            else if (auto* ret = dynamic_cast<RetInst*>(inst))
                replaceOperand(ret->res, replacements);
            else if (auto* gep = dynamic_cast<GEPInst*>(inst))
            {
                replaceOperand(gep->basePtr, replacements);
                for (Operand*& index : gep->idxs) replaceOperand(index, replacements);
            }
            else if (auto* convert = dynamic_cast<FP2SIInst*>(inst))
                replaceOperand(convert->src, replacements);
            else if (auto* convert = dynamic_cast<SI2FPInst*>(inst))
                replaceOperand(convert->src, replacements);
            else if (auto* convert = dynamic_cast<ZextInst*>(inst))
                replaceOperand(convert->src, replacements);
            else if (auto* phi = dynamic_cast<PhiInst*>(inst))
            {
                for (auto& [label, value] : phi->incomingVals)
                {
                    (void)label;
                    replaceOperand(value, replacements);
                }
            }
            else
                ERROR("Mem2Reg encountered an unsupported instruction");
        }

        void markCandidateInstructions(const Candidate& candidate, InstructionSet& instructionsToDelete)
        {
            instructionsToDelete.insert(candidate.alloca);
            for (const auto& [block, load] : candidate.loads)
            {
                (void)block;
                instructionsToDelete.insert(load);
            }
            for (const auto& [block, store] : candidate.stores)
            {
                (void)block;
                instructionsToDelete.insert(store);
            }
        }
    }  // namespace

    void Mem2RegPass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;

        // 仅入口块中的固定标量 Alloca 具有覆盖整个函数的生命周期。
        Block*       entry   = function.blocks.begin()->second;
        const size_t entryId = function.blocks.begin()->first;
        CandidateMap candidates;
        for (Instruction* inst : entry->insts)
        {
            auto* alloca = dynamic_cast<AllocaInst*>(inst);
            if (!alloca || !alloca->dims.empty() || alloca->dynamicCount ||
                (alloca->dt != DataType::I32 && alloca->dt != DataType::F32) || !alloca->res ||
                alloca->res->getType() != OperandType::REG)
                continue;
            candidates[alloca->res->getRegNum()].alloca = alloca;
        }
        if (candidates.empty()) return;

        // 一次扫描同时完成地址逃逸、定义块和 upward-exposed use 收集。
        for (auto& [blockId, block] : function.blocks)
        {
            std::set<size_t> storedInBlock;
            for (Instruction* inst : block->insts)
            {
                if (auto* load = dynamic_cast<LoadInst*>(inst))
                {
                    Candidate* candidate = findCandidate(load->ptr, candidates);
                    if (!candidate) continue;
                    const size_t reg = load->ptr->getRegNum();
                    candidate->recordAccess(block);
                    candidate->loads.emplace_back(block, load);
                    if (!storedInBlock.count(reg)) candidate->upwardUseBlocks.insert(blockId);
                    if (load->dt != candidate->alloca->dt || !load->res ||
                        load->res->getType() != OperandType::REG)
                        candidate->escaped = true;
                }
                else if (auto* store = dynamic_cast<StoreInst*>(inst))
                {
                    Candidate* candidate = findCandidate(store->ptr, candidates);
                    if (candidate)
                    {
                        const size_t reg = store->ptr->getRegNum();
                        candidate->recordAccess(block);
                        candidate->stores.emplace_back(block, store);
                        candidate->defBlocks.insert(blockId);
                        storedInBlock.insert(reg);
                        if (store->dt != candidate->alloca->dt) candidate->escaped = true;
                    }
                    markEscaped(store->val, candidates);
                }
                else
                    markOtherSourceUses(inst, candidates);
            }
        }

        std::set<size_t> deadCandidates;
        std::set<size_t> simpleCandidates;
        std::set<size_t> fullCandidates;
        for (const auto& [reg, candidate] : candidates)
        {
            if (candidate.escaped) continue;
            if (candidate.loads.empty())
                deadCandidates.insert(reg);
            else if (!candidate.multipleBlocks && candidate.upwardUseBlocks.empty())
                simpleCandidates.insert(reg);
            else
                fullCandidates.insert(reg);
        }

        ReplacementMap replacements;
        InstructionSet instructionsToDelete;
        for (size_t reg : deadCandidates)
        {
            const Candidate& candidate = candidates.at(reg);
            instructionsToDelete.insert(candidate.alloca);
            for (const auto& [block, store] : candidate.stores)
            {
                (void)block;
                instructionsToDelete.insert(store);
            }
        }

        // 同块已初始化变量走快速路径，不构建 CFG 或 DomInfo。
        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            std::map<size_t, Operand*> currentValues;
            for (Instruction* inst : block->insts)
            {
                if (auto* store = dynamic_cast<StoreInst*>(inst))
                {
                    Candidate* candidate = findCandidate(store->ptr, candidates);
                    if (!candidate) continue;
                    const size_t reg = store->ptr->getRegNum();
                    if (simpleCandidates.count(reg)) currentValues[reg] = store->val;
                }
                else if (auto* load = dynamic_cast<LoadInst*>(inst))
                {
                    Candidate* candidate = findCandidate(load->ptr, candidates);
                    if (!candidate) continue;
                    const size_t reg = load->ptr->getRegNum();
                    if (!simpleCandidates.count(reg)) continue;
                    auto current = currentValues.find(reg);
                    if (current == currentValues.end())
                        ERROR("Simple mem2reg candidate %zu unexpectedly has an uninitialized load", reg);
                    replacements[load->res->getRegNum()] = current->second;
                }
            }
        }
        for (size_t reg : simpleCandidates) markCandidateInstructions(candidates.at(reg), instructionsToDelete);

        Analysis::CFG*     cfg = nullptr;
        Analysis::DomInfo* dom = nullptr;
        if (!fullCandidates.empty())
        {
            cfg = Analysis::AM.get<Analysis::CFG>(function);
            dom = Analysis::AM.get<Analysis::DomInfo>(function);

            // 前置 Pass 正常会删除不可达块；独立运行时对含不可达访问的变量保守放弃提升。
            std::set<size_t> unreachableCandidates;
            for (size_t reg : fullCandidates)
            {
                const Candidate& candidate = candidates.at(reg);
                for (const auto& [block, load] : candidate.loads)
                {
                    (void)load;
                    if (!dom->isReachable(block->blockId)) unreachableCandidates.insert(reg);
                }
                for (const auto& [block, store] : candidate.stores)
                {
                    (void)store;
                    if (!dom->isReachable(block->blockId)) unreachableCandidates.insert(reg);
                }
            }
            for (size_t reg : unreachableCandidates) fullCandidates.erase(reg);
        }

        PhiByBlock phisByBlock;
        if (!fullCandidates.empty())
        {
            const auto& domFrontier = dom->getDomFrontier();
            for (size_t reg : fullCandidates)
            {
                Candidate& candidate = candidates.at(reg);

                // 种子即使也是定义块也必须传播，覆盖块内先 Load、后 Store 的循环情形。
                std::queue<size_t> liveWork;
                for (size_t blockId : candidate.upwardUseBlocks)
                    if (candidate.liveInBlocks.insert(blockId).second) liveWork.push(blockId);
                while (!liveWork.empty())
                {
                    const size_t blockId = liveWork.front();
                    liveWork.pop();
                    if (blockId >= cfg->invG_id.size())
                        ERROR("Mem2Reg live-in block %zu is outside the CFG", blockId);
                    for (size_t predecessor : cfg->invG_id[blockId])
                    {
                        if (candidate.defBlocks.count(predecessor)) continue;
                        if (candidate.liveInBlocks.insert(predecessor).second) liveWork.push(predecessor);
                    }
                }

                std::queue<size_t> idfWork;
                std::set<size_t>   queued(candidate.defBlocks.begin(), candidate.defBlocks.end());
                for (size_t blockId : candidate.defBlocks) idfWork.push(blockId);
                while (!idfWork.empty())
                {
                    const size_t blockId = idfWork.front();
                    idfWork.pop();
                    if (blockId >= domFrontier.size())
                        ERROR("Mem2Reg definition block %zu is outside the dominance frontier", blockId);
                    for (int frontierIdInt : domFrontier[blockId])
                    {
                        if (frontierIdInt < 0) ERROR("Mem2Reg encountered a negative dominance-frontier ID");
                        const size_t frontierId = static_cast<size_t>(frontierIdInt);
                        if (!candidate.liveInBlocks.count(frontierId) || candidate.insertedPhis.count(frontierId))
                            continue;
                        Block* frontierBlock = function.getBlock(frontierId);
                        if (!frontierBlock) ERROR("Mem2Reg Phi target block %zu does not exist", frontierId);

                        auto* phi = new PhiInst(candidate.alloca->dt, getRegOperand(function.getNewRegId()));
                        frontierBlock->insertFront(phi);
                        candidate.insertedPhis[frontierId] = phi;
                        phisByBlock[frontierId].emplace_back(reg, phi);
                        if (!candidate.defBlocks.count(frontierId) && queued.insert(frontierId).second)
                            idfWork.push(frontierId);
                    }
                }
            }

            std::map<size_t, std::vector<Operand*>> valueStacks;
            for (size_t reg : fullCandidates) valueStacks[reg].push_back(getUndefOperand());

            const auto& domTree = dom->getDomTree();
            std::function<void(size_t)> renameBlock = [&](size_t blockId) {
                Block* block = function.getBlock(blockId);
                if (!block) ERROR("Mem2Reg dominator-tree block %zu does not exist", blockId);

                std::map<size_t, size_t> pushCounts;
                auto phiIt = phisByBlock.find(blockId);
                if (phiIt != phisByBlock.end())
                    for (const auto& [reg, phi] : phiIt->second)
                    {
                        valueStacks[reg].push_back(phi->res);
                        ++pushCounts[reg];
                    }

                for (Instruction* inst : block->insts)
                {
                    if (auto* store = dynamic_cast<StoreInst*>(inst))
                    {
                        Candidate* candidate = findCandidate(store->ptr, candidates);
                        if (!candidate) continue;
                        const size_t reg = store->ptr->getRegNum();
                        if (!fullCandidates.count(reg)) continue;
                        valueStacks[reg].push_back(store->val);
                        ++pushCounts[reg];
                    }
                    else if (auto* load = dynamic_cast<LoadInst*>(inst))
                    {
                        Candidate* candidate = findCandidate(load->ptr, candidates);
                        if (!candidate) continue;
                        const size_t reg = load->ptr->getRegNum();
                        if (!fullCandidates.count(reg)) continue;
                        if (valueStacks[reg].empty()) ERROR("Mem2Reg value stack for %zu is empty", reg);
                        replacements[load->res->getRegNum()] = valueStacks[reg].back();
                    }
                }

                if (blockId >= cfg->G_id.size()) ERROR("Mem2Reg block %zu is outside the CFG", blockId);
                for (size_t successor : cfg->G_id[blockId])
                {
                    auto successorPhis = phisByBlock.find(successor);
                    if (successorPhis == phisByBlock.end()) continue;
                    for (const auto& [reg, phi] : successorPhis->second)
                    {
                        if (valueStacks[reg].empty()) ERROR("Mem2Reg value stack for %zu is empty", reg);
                        phi->addIncoming(valueStacks[reg].back(), getLabelOperand(blockId));
                    }
                }

                if (blockId >= domTree.size()) ERROR("Mem2Reg block %zu is outside the dominator tree", blockId);
                for (int childInt : domTree[blockId])
                {
                    if (childInt < 0) ERROR("Mem2Reg encountered a negative dominator-tree block ID");
                    renameBlock(static_cast<size_t>(childInt));
                }

                for (const auto& [reg, count] : pushCounts)
                {
                    if (valueStacks[reg].size() < count + 1)
                        ERROR("Mem2Reg value stack underflow for %zu", reg);
                    for (size_t i = 0; i < count; ++i) valueStacks[reg].pop_back();
                }
            };
            renameBlock(entryId);

            // 新增 Phi 的 incoming 必须与真实 CFG 前驱完全一致，不引入虚拟入口。
            for (size_t reg : fullCandidates)
            {
                Candidate& candidate = candidates.at(reg);
                for (const auto& [blockId, phi] : candidate.insertedPhis)
                {
                    if (blockId >= cfg->invG_id.size()) ERROR("Mem2Reg Phi block %zu is outside the CFG", blockId);
                    std::set<size_t> actualPredecessors(cfg->invG_id[blockId].begin(), cfg->invG_id[blockId].end());
                    std::set<size_t> phiPredecessors;
                    for (const auto& [label, value] : phi->incomingVals)
                    {
                        (void)value;
                        if (!label || label->getType() != OperandType::LABEL)
                            ERROR("Mem2Reg Phi in block %zu has a non-label incoming", blockId);
                        phiPredecessors.insert(static_cast<LabelOperand*>(label)->lnum);
                    }
                    if (actualPredecessors != phiPredecessors)
                        ERROR("Mem2Reg Phi for alloca %zu in block %zu does not match CFG predecessors", reg, blockId);
                }
                markCandidateInstructions(candidate, instructionsToDelete);
            }
        }

        if (instructionsToDelete.empty()) return;

        // 所有变量统一做一次多级替换，覆盖原有 Phi、新增 Phi 与跨变量替换链。
        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            for (Instruction* inst : block->insts)
                if (!instructionsToDelete.count(inst)) replaceSourceOperands(inst, replacements);

            for (auto it = block->insts.begin(); it != block->insts.end();)
            {
                if (!instructionsToDelete.count(*it))
                {
                    ++it;
                    continue;
                }
                delete *it;
                it = block->insts.erase(it);
            }
        }
        Analysis::AM.invalidate(function);
    }
}  // namespace ME
