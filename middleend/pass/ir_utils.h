#ifndef __MIDDLEEND_PASS_IR_UTILS_H__
#define __MIDDLEEND_PASS_IR_UTILS_H__

#include <middleend/module/ir_function.h>
#include <functional>
#include <map>
#include <set>
#include <vector>

namespace ME::IRUtils
{
    using OperandSlotVisitor  = std::function<void(Operand*&)>;
    using ReplacementMap      = std::map<size_t, Operand*>;
    using DefMap              = std::map<size_t, Instruction*>;
    using UseCountMap         = std::map<size_t, size_t>;
    using InstructionSet      = std::set<Instruction*>;
    using InstructionBlockMap = std::map<Instruction*, size_t>;

    struct UseSite
    {
        Instruction* user        = nullptr;
        size_t       blockId     = 0;
        bool         isPhiEdge   = false;
        size_t       predecessor = 0;
    };
    using UseSiteMap = std::map<size_t, std::vector<UseSite>>;

    // 仅遍历指令读取的 Operand，不包含结果定义和 Phi 的前驱标签。
    void forEachSourceOperand(Instruction& inst, const OperandSlotVisitor& visitor);

    // 返回指令定义的结果；无 SSA 结果的指令返回 nullptr。
    Operand* getResultOperand(Instruction& inst);

    Operand* resolveReplacement(Operand* operand, const ReplacementMap& replacements);
    void     replaceSourceOperands(Instruction& inst, const ReplacementMap& replacements);
    void     replaceAllSourceOperands(
            Function& function, const ReplacementMap& replacements, const InstructionSet& ignored);

    DefMap              buildDefMap(Function& function);
    UseCountMap         buildUseCountMap(Function& function);
    InstructionBlockMap buildInstructionBlockMap(Function& function);

    // Phi incoming 的使用点位于对应前驱边，其 blockId/predecessor 均为该前驱块。
    UseSiteMap buildUseSiteMap(Function& function);

    // 从基本块容器移除、释放指定指令；返回是否实际删除了指令。
    bool eraseInstructions(Function& function, const InstructionSet& instructions);
}  // namespace ME::IRUtils

#endif  // __MIDDLEEND_PASS_IR_UTILS_H__
