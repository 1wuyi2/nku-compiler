#include <middleend/pass/ir_utils.h>
#include <middleend/module/ir_instruction.h>
#include <debug.h>

namespace ME::IRUtils
{
    void forEachSourceOperand(Instruction& inst, const OperandSlotVisitor& visitor)
    {
        if (auto* load = dynamic_cast<LoadInst*>(&inst))
            visitor(load->ptr);
        else if (auto* store = dynamic_cast<StoreInst*>(&inst))
        {
            visitor(store->val);
            visitor(store->ptr);
        }
        else if (auto* arithmetic = dynamic_cast<ArithmeticInst*>(&inst))
        {
            visitor(arithmetic->lhs);
            visitor(arithmetic->rhs);
        }
        else if (auto* compare = dynamic_cast<IcmpInst*>(&inst))
        {
            visitor(compare->lhs);
            visitor(compare->rhs);
        }
        else if (auto* compare = dynamic_cast<FcmpInst*>(&inst))
        {
            visitor(compare->lhs);
            visitor(compare->rhs);
        }
        else if (auto* alloca = dynamic_cast<AllocaInst*>(&inst))
            visitor(alloca->dynamicCount);
        else if (auto* branch = dynamic_cast<BrCondInst*>(&inst))
        {
            visitor(branch->cond);
            visitor(branch->trueTar);
            visitor(branch->falseTar);
        }
        else if (auto* branch = dynamic_cast<BrUncondInst*>(&inst))
            visitor(branch->target);
        else if (auto* global = dynamic_cast<GlbVarDeclInst*>(&inst))
            visitor(global->init);
        else if (auto* call = dynamic_cast<CallInst*>(&inst))
        {
            for (auto& [type, argument] : call->args)
            {
                (void)type;
                visitor(argument);
            }
        }
        else if (dynamic_cast<FuncDeclInst*>(&inst) || dynamic_cast<FuncDefInst*>(&inst)) {}
        else if (auto* ret = dynamic_cast<RetInst*>(&inst))
            visitor(ret->res);
        else if (auto* gep = dynamic_cast<GEPInst*>(&inst))
        {
            visitor(gep->basePtr);
            for (Operand*& index : gep->idxs) visitor(index);
        }
        else if (auto* convert = dynamic_cast<FP2SIInst*>(&inst))
            visitor(convert->src);
        else if (auto* convert = dynamic_cast<SI2FPInst*>(&inst))
            visitor(convert->src);
        else if (auto* convert = dynamic_cast<ZextInst*>(&inst))
            visitor(convert->src);
        else if (auto* phi = dynamic_cast<PhiInst*>(&inst))
        {
            for (auto& [label, value] : phi->incomingVals)
            {
                (void)label;
                visitor(value);
            }
        }
        else
            ERROR("IRUtils encountered an unsupported instruction");
    }

    Operand* getResultOperand(Instruction& inst)
    {
        if (auto* load = dynamic_cast<LoadInst*>(&inst)) return load->res;
        if (auto* arithmetic = dynamic_cast<ArithmeticInst*>(&inst)) return arithmetic->res;
        if (auto* compare = dynamic_cast<IcmpInst*>(&inst)) return compare->res;
        if (auto* compare = dynamic_cast<FcmpInst*>(&inst)) return compare->res;
        if (auto* alloca = dynamic_cast<AllocaInst*>(&inst)) return alloca->res;
        if (auto* call = dynamic_cast<CallInst*>(&inst)) return call->res;
        if (auto* gep = dynamic_cast<GEPInst*>(&inst)) return gep->res;
        if (auto* convert = dynamic_cast<FP2SIInst*>(&inst)) return convert->dest;
        if (auto* convert = dynamic_cast<SI2FPInst*>(&inst)) return convert->dest;
        if (auto* convert = dynamic_cast<ZextInst*>(&inst)) return convert->dest;
        if (auto* phi = dynamic_cast<PhiInst*>(&inst)) return phi->res;
        return nullptr;
    }

    Operand* resolveReplacement(Operand* operand, const ReplacementMap& replacements)
    {
        std::set<size_t> visited;
        while (operand && operand->getType() == OperandType::REG)
        {
            const size_t reg = operand->getRegNum();
            auto         it  = replacements.find(reg);
            if (it == replacements.end()) break;
            if (!visited.insert(reg).second) ERROR("Cyclic IR operand replacement for register %zu", reg);
            operand = it->second;
        }
        return operand;
    }

    void replaceSourceOperands(Instruction& inst, const ReplacementMap& replacements)
    {
        forEachSourceOperand(inst, [&](Operand*& operand) { operand = resolveReplacement(operand, replacements); });
    }

    void replaceAllSourceOperands(Function& function, const ReplacementMap& replacements, const InstructionSet& ignored)
    {
        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            for (Instruction* inst : block->insts)
                if (!ignored.count(inst)) replaceSourceOperands(*inst, replacements);
        }
    }

    DefMap buildDefMap(Function& function)
    {
        DefMap definitions;
        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            for (Instruction* inst : block->insts)
            {
                Operand* result = getResultOperand(*inst);
                if (!result || result->getType() != OperandType::REG) continue;
                const size_t reg = result->getRegNum();
                if (!definitions.emplace(reg, inst).second) ERROR("Register %zu has multiple definitions", reg);
            }
        }
        return definitions;
    }

    UseCountMap buildUseCountMap(Function& function)
    {
        UseCountMap useCounts;
        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            for (Instruction* inst : block->insts)
            {
                forEachSourceOperand(*inst, [&](Operand*& operand) {
                    if (operand && operand->getType() == OperandType::REG) ++useCounts[operand->getRegNum()];
                });
            }
        }
        return useCounts;
    }

    InstructionBlockMap buildInstructionBlockMap(Function& function)
    {
        InstructionBlockMap locations;
        for (auto& [blockId, block] : function.blocks)
            for (Instruction* inst : block->insts)
                if (!locations.emplace(inst, blockId).second) ERROR("Instruction occurs in multiple basic blocks");
        return locations;
    }

    UseSiteMap buildUseSiteMap(Function& function)
    {
        UseSiteMap uses;
        for (auto& [blockId, block] : function.blocks)
        {
            for (Instruction* inst : block->insts)
            {
                if (auto* phi = dynamic_cast<PhiInst*>(inst))
                {
                    for (const auto& [label, value] : phi->incomingVals)
                    {
                        if (!label || label->getType() != OperandType::LABEL)
                            ERROR("Phi in block %zu has a non-label incoming edge", blockId);
                        if (!value || value->getType() != OperandType::REG) continue;
                        const size_t predecessor = static_cast<LabelOperand*>(label)->lnum;
                        uses[value->getRegNum()].push_back({inst, predecessor, true, predecessor});
                    }
                    continue;
                }

                forEachSourceOperand(*inst, [&](Operand*& operand) {
                    if (operand && operand->getType() == OperandType::REG)
                        uses[operand->getRegNum()].push_back({inst, blockId, false, 0});
                });
            }
        }
        return uses;
    }

    bool eraseInstructions(Function& function, const InstructionSet& instructions)
    {
        bool changed = false;
        for (auto& [blockId, block] : function.blocks)
        {
            (void)blockId;
            for (auto it = block->insts.begin(); it != block->insts.end();)
            {
                if (!instructions.count(*it))
                {
                    ++it;
                    continue;
                }
                delete *it;
                it      = block->insts.erase(it);
                changed = true;
            }
        }
        return changed;
    }
}  // namespace ME::IRUtils
