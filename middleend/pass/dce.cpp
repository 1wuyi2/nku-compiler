#include <middleend/pass/dce.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/ir_utils.h>
#include <middleend/module/ir_instruction.h>
#include <debug.h>
#include <queue>
#include <set>

namespace ME
{
    namespace
    {
        bool isSafeDeadArithmetic(Operator opcode)
        {
            switch (opcode)
            {
                case Operator::ADD:
                case Operator::SUB:
                case Operator::MUL:
                case Operator::BITXOR:
                case Operator::BITAND:
                case Operator::SHL:
                case Operator::ASHR:
                case Operator::LSHR:
                case Operator::FADD:
                case Operator::FSUB:
                case Operator::FMUL:
                case Operator::FDIV: return true;
                // 整数除零/取模可能在目标机上产生异常，普通 DCE 保守保留。
                case Operator::DIV:
                case Operator::MOD:
                default: return false;
            }
        }

        bool isSafeToDelete(Instruction& inst)
        {
            // 明确白名单：未来增加的新指令不会自动进入普通 DCE。
            if (auto* arithmetic = dynamic_cast<ArithmeticInst*>(&inst))
                return isSafeDeadArithmetic(arithmetic->opcode);
            if (dynamic_cast<IcmpInst*>(&inst) || dynamic_cast<FcmpInst*>(&inst) ||
                dynamic_cast<SI2FPInst*>(&inst) || dynamic_cast<FP2SIInst*>(&inst) ||
                dynamic_cast<ZextInst*>(&inst) || dynamic_cast<PhiInst*>(&inst) || dynamic_cast<GEPInst*>(&inst))
                return true;
            return false;
        }
    }  // namespace

    void DCEPass::runOnFunction(Function& function)
    {
        IRUtils::DefMap      definitions = IRUtils::buildDefMap(function);
        IRUtils::UseCountMap useCounts   = IRUtils::buildUseCountMap(function);

        std::queue<Instruction*> worklist;
        std::set<Instruction*>   scheduled;
        auto enqueueIfDead = [&](Instruction* inst) {
            if (!inst || scheduled.count(inst) || !isSafeToDelete(*inst)) return;
            Operand* result = IRUtils::getResultOperand(*inst);
            if (!result || result->getType() != OperandType::REG) return;
            if (useCounts[result->getRegNum()] != 0) return;
            scheduled.insert(inst);
            worklist.push(inst);
        };

        for (const auto& [reg, inst] : definitions)
        {
            (void)reg;
            enqueueIfDead(inst);
        }

        IRUtils::InstructionSet instructionsToDelete;
        while (!worklist.empty())
        {
            Instruction* inst = worklist.front();
            worklist.pop();
            if (!instructionsToDelete.insert(inst).second) continue;

            IRUtils::forEachSourceOperand(*inst, [&](Operand*& operand) {
                if (!operand || operand->getType() != OperandType::REG) return;
                const size_t sourceReg = operand->getRegNum();
                auto         useIt     = useCounts.find(sourceReg);
                if (useIt == useCounts.end() || useIt->second == 0)
                    ERROR("DCE use count underflow for register %zu", sourceReg);
                --useIt->second;
                if (useIt->second != 0) return;

                auto defIt = definitions.find(sourceReg);
                if (defIt != definitions.end()) enqueueIfDead(defIt->second);
            });
        }

        if (instructionsToDelete.empty()) return;
        IRUtils::eraseInstructions(function, instructionsToDelete);
        Analysis::AM.invalidate(function);
    }
}  // namespace ME
