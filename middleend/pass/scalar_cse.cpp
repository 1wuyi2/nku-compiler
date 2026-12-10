#include <middleend/pass/scalar_cse.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/analysis/dominfo.h>
#include <middleend/pass/ir_utils.h>
#include <middleend/module/ir_instruction.h>
#include <transfer.h>
#include <debug.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ME
{
    namespace
    {
        void hashCombine(size_t& seed, size_t value)
        {
            seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6U) + (seed >> 2U);
        }

        struct OperandKey
        {
            OperandType type    = OperandType::UNKNOWN;
            uint64_t    payload = 0;
            std::string text;

            bool operator==(const OperandKey& other) const
            {
                return type == other.type && payload == other.payload && text == other.text;
            }

            bool operator<(const OperandKey& other) const
            {
                if (type != other.type) return static_cast<int>(type) < static_cast<int>(other.type);
                if (payload != other.payload) return payload < other.payload;
                return text < other.text;
            }
        };

        struct OperandKeyHash
        {
            size_t operator()(const OperandKey& key) const
            {
                size_t seed = std::hash<int>{}(static_cast<int>(key.type));
                hashCombine(seed, std::hash<uint64_t>{}(key.payload));
                hashCombine(seed, std::hash<std::string>{}(key.text));
                return seed;
            }
        };

        struct ExpressionKey
        {
            Operator                  opcode        = Operator::OTHER;
            DataType                  primaryType   = DataType::UNK;
            DataType                  secondaryType = DataType::UNK;
            int                       predicate     = 0;
            size_t                    operandCount  = 0;
            std::array<OperandKey, 2> operands{};

            bool operator==(const ExpressionKey& other) const
            {
                if (opcode != other.opcode || primaryType != other.primaryType ||
                    secondaryType != other.secondaryType || predicate != other.predicate ||
                    operandCount != other.operandCount)
                    return false;
                for (size_t i = 0; i < operandCount; ++i)
                    if (!(operands[i] == other.operands[i])) return false;
                return true;
            }
        };

        struct ExpressionKeyHash
        {
            size_t operator()(const ExpressionKey& key) const
            {
                size_t seed = std::hash<int>{}(static_cast<int>(key.opcode));
                hashCombine(seed, std::hash<int>{}(static_cast<int>(key.primaryType)));
                hashCombine(seed, std::hash<int>{}(static_cast<int>(key.secondaryType)));
                hashCombine(seed, std::hash<int>{}(key.predicate));
                hashCombine(seed, std::hash<size_t>{}(key.operandCount));
                OperandKeyHash operandHash;
                for (size_t i = 0; i < key.operandCount; ++i) hashCombine(seed, operandHash(key.operands[i]));
                return seed;
            }
        };

        OperandKey makeOperandKey(Operand* operand)
        {
            if (!operand) ERROR("Scalar CSE encountered a null expression operand");

            OperandKey key;
            key.type = operand->getType();
            switch (key.type)
            {
                case OperandType::REG: key.payload = operand->getRegNum(); break;
                case OperandType::IMMEI32:
                    key.payload = static_cast<uint32_t>(static_cast<ImmeI32Operand*>(operand)->value);
                    break;
                case OperandType::IMMEF32:
                    // 使用 float 原始位型，确保 +0.0、-0.0 以及不同 NaN 位型不会被误合并。
                    key.payload = static_cast<uint32_t>(FLOAT_TO_INT_BITS(
                        static_cast<ImmeF32Operand*>(operand)->value));
                    break;
                case OperandType::GLOBAL: key.text = static_cast<GlobalOperand*>(operand)->name; break;
                case OperandType::LABEL: key.payload = static_cast<LabelOperand*>(operand)->lnum; break;
                case OperandType::UNDEF: break;
                case OperandType::UNKNOWN:
                case OperandType::IMMEI64:
                    // 当前项目没有公开的 I64 立即数类；保留类型并使用其规范 IR 文本作语义后备。
                    key.text = operand->toString();
                    break;
            }
            return key;
        }

        bool isIntegerCommutative(Operator opcode)
        {
            return opcode == Operator::ADD || opcode == Operator::MUL || opcode == Operator::BITAND ||
                   opcode == Operator::BITXOR;
        }

        bool isCSECandidateArithmetic(Operator opcode)
        {
            switch (opcode)
            {
                case Operator::ADD:
                case Operator::SUB:
                case Operator::MUL:
                case Operator::DIV:
                case Operator::MOD:
                case Operator::BITXOR:
                case Operator::BITAND:
                case Operator::SHL:
                case Operator::ASHR:
                case Operator::LSHR:
                case Operator::FADD:
                case Operator::FSUB:
                case Operator::FMUL:
                case Operator::FDIV: return true;
                default: return false;
            }
        }

        std::optional<ExpressionKey> makeExpressionKey(
            Instruction& inst, const IRUtils::ReplacementMap& replacements)
        {
            ExpressionKey key;
            Operand*      sources[2] = {nullptr, nullptr};

            if (auto* arithmetic = dynamic_cast<ArithmeticInst*>(&inst))
            {
                if (!isCSECandidateArithmetic(arithmetic->opcode)) return std::nullopt;
                key.opcode       = arithmetic->opcode;
                key.primaryType  = arithmetic->dt;
                key.operandCount = 2;
                sources[0]       = arithmetic->lhs;
                sources[1]       = arithmetic->rhs;
            }
            else if (auto* compare = dynamic_cast<IcmpInst*>(&inst))
            {
                key.opcode       = Operator::ICMP;
                key.primaryType  = compare->dt;
                key.predicate    = static_cast<int>(compare->cond);
                key.operandCount = 2;
                sources[0]       = compare->lhs;
                sources[1]       = compare->rhs;
            }
            else if (auto* compare = dynamic_cast<FcmpInst*>(&inst))
            {
                key.opcode       = Operator::FCMP;
                key.primaryType  = compare->dt;
                key.predicate    = static_cast<int>(compare->cond);
                key.operandCount = 2;
                sources[0]       = compare->lhs;
                sources[1]       = compare->rhs;
            }
            else if (auto* convert = dynamic_cast<SI2FPInst*>(&inst))
            {
                key.opcode        = Operator::SITOFP;
                key.primaryType   = DataType::I32;
                key.secondaryType = DataType::F32;
                key.operandCount  = 1;
                sources[0]        = convert->src;
            }
            else if (auto* convert = dynamic_cast<FP2SIInst*>(&inst))
            {
                key.opcode        = Operator::FPTOSI;
                key.primaryType   = DataType::F32;
                key.secondaryType = DataType::I32;
                key.operandCount  = 1;
                sources[0]        = convert->src;
            }
            else if (auto* convert = dynamic_cast<ZextInst*>(&inst))
            {
                key.opcode        = Operator::ZEXT;
                key.primaryType   = convert->from;
                key.secondaryType = convert->to;
                key.operandCount  = 1;
                sources[0]        = convert->src;
            }
            else
                return std::nullopt;

            for (size_t i = 0; i < key.operandCount; ++i)
            {
                sources[i] = IRUtils::resolveReplacement(sources[i], replacements);
                if (!sources[i] || sources[i]->getType() == OperandType::UNDEF) return std::nullopt;
                key.operands[i] = makeOperandKey(sources[i]);
            }

            // 浮点操作数不重排；整数等值比较与明确满足交换律的整数运算才规范化。
            const bool commutativeCompare = key.opcode == Operator::ICMP &&
                                            (key.predicate == static_cast<int>(ICmpOp::EQ) ||
                                                key.predicate == static_cast<int>(ICmpOp::NE));
            if (key.operandCount == 2 && (isIntegerCommutative(key.opcode) || commutativeCompare) &&
                key.operands[1] < key.operands[0])
                std::swap(key.operands[0], key.operands[1]);
            return key;
        }
    }  // namespace

    void ScalarCSEPass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;

        Analysis::DomInfo* dom = Analysis::AM.get<Analysis::DomInfo>(function);
        const auto&        domTree = dom->getDomTree();
        const size_t       entryId = function.blocks.begin()->first;

        using AvailableMap = std::unordered_map<ExpressionKey, std::vector<Operand*>, ExpressionKeyHash>;
        AvailableMap            available;
        IRUtils::ReplacementMap replacements;
        IRUtils::InstructionSet instructionsToDelete;

        std::function<void(size_t)> visitBlock = [&](size_t blockId) {
            Block* block = function.getBlock(blockId);
            if (!block) ERROR("Scalar CSE dominator-tree block %zu does not exist", blockId);

            std::vector<ExpressionKey> introduced;
            for (Instruction* inst : block->insts)
            {
                std::optional<ExpressionKey> key = makeExpressionKey(*inst, replacements);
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
