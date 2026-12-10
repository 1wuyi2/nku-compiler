#include <middleend/pass/simple_mem2reg.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/module/ir_instruction.h>
#include <debug.h>
#include <map>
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
            std::map<size_t, Operand*>                 replacements;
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
                ERROR("SimpleMem2Reg encountered an unsupported instruction");
        }

        Operand* resolveReplacement(Operand* operand, const ReplacementMap& replacements)
        {
            std::set<size_t> visited;
            while (operand && operand->getType() == OperandType::REG)
            {
                const size_t reg = operand->getRegNum();
                auto         it  = replacements.find(reg);
                if (it == replacements.end()) break;
                if (!visited.insert(reg).second) ERROR("Cyclic simple mem2reg replacement for register %zu", reg);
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
                ERROR("SimpleMem2Reg encountered an unsupported instruction");
        }
    }  // namespace

    void SimpleMem2RegPass::runOnFunction(Function& function)
    {
        CandidateMap candidates;
        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            for (Instruction* inst : block->insts)
            {
                auto* alloca = dynamic_cast<AllocaInst*>(inst);
                if (!alloca || !alloca->dims.empty() || alloca->dynamicCount ||
                    (alloca->dt != DataType::I32 && alloca->dt != DataType::F32) || !alloca->res ||
                    alloca->res->getType() != OperandType::REG)
                    continue;
                candidates[alloca->res->getRegNum()].alloca = alloca;
            }
        }
        if (candidates.empty()) return;

        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            for (Instruction* inst : block->insts)
            {
                if (auto* load = dynamic_cast<LoadInst*>(inst))
                {
                    Candidate* candidate = findCandidate(load->ptr, candidates);
                    if (!candidate) continue;
                    candidate->recordAccess(block);
                    candidate->loads.emplace_back(block, load);
                    if (load->dt != candidate->alloca->dt) candidate->escaped = true;
                }
                else if (auto* store = dynamic_cast<StoreInst*>(inst))
                {
                    Candidate* candidate = findCandidate(store->ptr, candidates);
                    if (candidate)
                    {
                        candidate->recordAccess(block);
                        candidate->stores.emplace_back(block, store);
                        if (store->dt != candidate->alloca->dt) candidate->escaped = true;
                    }
                    markEscaped(store->val, candidates);
                }
                else
                    markOtherSourceUses(inst, candidates);
            }
        }

        std::set<size_t> noUseCandidates;
        std::set<size_t> promotableCandidates;
        for (auto& [reg, candidate] : candidates)
        {
            if (candidate.escaped) continue;
            if (candidate.loads.empty())
                noUseCandidates.insert(reg);
            else if (!candidate.multipleBlocks)
                promotableCandidates.insert(reg);
        }

        std::set<size_t> uninitializedCandidates;
        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            std::map<size_t, Operand*> currentValues;
            for (Instruction* inst : block->insts)
            {
                if (auto* store = dynamic_cast<StoreInst*>(inst))
                {
                    if (!store->ptr || store->ptr->getType() != OperandType::REG) continue;
                    const size_t ptrReg = store->ptr->getRegNum();
                    if (promotableCandidates.count(ptrReg)) currentValues[ptrReg] = store->val;
                }
                else if (auto* load = dynamic_cast<LoadInst*>(inst))
                {
                    if (!load->ptr || load->ptr->getType() != OperandType::REG) continue;
                    const size_t ptrReg = load->ptr->getRegNum();
                    if (!promotableCandidates.count(ptrReg)) continue;

                    auto current = currentValues.find(ptrReg);
                    if (current == currentValues.end() || !load->res || load->res->getType() != OperandType::REG)
                    {
                        uninitializedCandidates.insert(ptrReg);
                        continue;
                    }
                    candidates[ptrReg].replacements[load->res->getRegNum()] = current->second;
                }
            }
        }
        for (size_t reg : uninitializedCandidates) promotableCandidates.erase(reg);

        ReplacementMap         replacements;
        std::set<Instruction*> instructionsToDelete;
        for (size_t reg : noUseCandidates)
        {
            Candidate& candidate = candidates[reg];
            instructionsToDelete.insert(candidate.alloca);
            for (auto& [block, store] : candidate.stores)
            {
                (void)block;
                instructionsToDelete.insert(store);
            }
        }
        for (size_t reg : promotableCandidates)
        {
            Candidate& candidate = candidates[reg];
            instructionsToDelete.insert(candidate.alloca);
            for (auto& [loadReg, value] : candidate.replacements) replacements[loadReg] = value;
            for (auto& [block, load] : candidate.loads)
            {
                (void)block;
                instructionsToDelete.insert(load);
            }
            for (auto& [block, store] : candidate.stores)
            {
                (void)block;
                instructionsToDelete.insert(store);
            }
        }
        if (instructionsToDelete.empty()) return;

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
