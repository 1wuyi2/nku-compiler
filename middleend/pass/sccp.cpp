#include <middleend/pass/sccp.h>
#include <middleend/pass/ir_utils.h>
#include <middleend/pass/analysis/cfg.h>
#include <queue>

namespace ME::SCCP
{
    Value Result::valueOf(size_t reg) const
    {
        auto it = values.find(reg);
        return it == values.end() ? Value::overdefined() : it->second;
    }
    bool Result::isBlockExecutable(size_t block) const
    {
        return executableBlocks.count(block) != 0;
    }
    bool Result::isEdgeExecutable(size_t from, size_t to) const
    {
        return executableEdges.count({from, to}) != 0;
    }

    namespace
    {
        class Solver
        {
            Function& function;
            Analysis::CFG cfg;
            IRUtils::UseSiteMap uses;
            IRUtils::InstructionBlockMap locations;
            Result result;
            std::queue<Instruction*> work;
            IRUtils::InstructionSet pending;

            Value lookup(Operand* op) const
            {
                return result.valueOf(op->getRegNum());
            }
            Value read(Operand* op) const
            {
                return readOperand(op, [&](Operand* reg) { return lookup(reg); });
            }
            void enqueue(Instruction* inst)
            {
                auto loc = locations.find(inst);
                if (loc != locations.end() && result.isBlockExecutable(loc->second) &&
                    pending.insert(inst).second)
                    work.push(inst);
            }
            void activateBlock(size_t id)
            {
                auto it = cfg.id2block.find(id);
                if (it == cfg.id2block.end() || !result.executableBlocks.insert(id).second) return;
                for (Instruction* inst : it->second->insts)
                {
                    enqueue(inst);
                    if (inst->isTerminator()) break;
                }
            }
            void activateEdge(size_t from, size_t to)
            {
                if (!result.executableEdges.emplace(from, to).second) return;
                if (!result.isBlockExecutable(to))
                    activateBlock(to);
                else
                {
                    // A newly executable incoming edge may change an existing Phi.
                    for (Instruction* inst : cfg.id2block.at(to)->insts)
                    {
                        if (dynamic_cast<PhiInst*>(inst)) enqueue(inst);
                        if (inst->isTerminator()) break;
                    }
                }
            }
            void update(size_t reg, const Value& incoming)
            {
                Value& old = result.values.at(reg);
                const Value next = merge(old, incoming);
                if (next == old) return;
                old = next;
                auto it = uses.find(reg);
                if (it != uses.end())
                    for (const auto& use : it->second)
                        // UseSite::blockId for a Phi is its predecessor, not its owner.
                        enqueue(use.user);
            }
            Value evaluatePhi(PhiInst& phi, size_t block) const
            {
                // I64, pointer and other types remain conservative for stage 2.
                if (phi.dt != DataType::I32 && phi.dt != DataType::I1 && phi.dt != DataType::F32)
                    return Value::overdefined();
                Value value = Value::unknown();
                for (const auto& [label, operand] : phi.incomingVals)
                {
                    if (!label || label->getType() != OperandType::LABEL)
                        return Value::overdefined();
                    const size_t pred = static_cast<LabelOperand*>(label)->lnum;
                    if (!result.isEdgeExecutable(pred, block)) continue;
                    const Value incoming = read(operand);
                    if (incoming.state == State::CONSTANT)
                    {
                        const auto kind = incoming.constant->getType();
                        if ((phi.dt == DataType::F32 && kind != OperandType::IMMEF32) ||
                            (phi.dt != DataType::F32 && kind != OperandType::IMMEI32))
                            return Value::overdefined();
                        if (phi.dt == DataType::I1)
                        {
                            const int bit = static_cast<ImmeI32Operand*>(incoming.constant)->value;
                            if (bit != 0 && bit != 1) return Value::overdefined();
                        }
                    }
                    value = merge(value, incoming);
                    if (value.state == State::OVERDEFINED) break;
                }
                return value;
            }
            void visit(Instruction& inst)
            {
                const size_t block = locations.at(&inst);
                if (auto* branch = dynamic_cast<BrCondInst*>(&inst))
                {
                    const Value cond = read(branch->cond);
                    if (cond.state == State::UNKNOWN) return;
                    const size_t yes = static_cast<LabelOperand*>(branch->trueTar)->lnum;
                    const size_t no = static_cast<LabelOperand*>(branch->falseTar)->lnum;
                    if (cond.state == State::CONSTANT && cond.constant->getType() == OperandType::IMMEI32)
                    {
                        const int bit = static_cast<ImmeI32Operand*>(cond.constant)->value;
                        if (bit == 0 || bit == 1)
                        {
                            activateEdge(block, bit ? yes : no);
                            return;
                        }
                    }
                    activateEdge(block, yes);
                    activateEdge(block, no);
                    return;
                }
                if (auto* branch = dynamic_cast<BrUncondInst*>(&inst))
                {
                    activateEdge(block, static_cast<LabelOperand*>(branch->target)->lnum);
                    return;
                }
                Operand* dest = IRUtils::getResultOperand(inst);
                if (!dest || dest->getType() != OperandType::REG) return;
                const size_t reg = dest->getRegNum();
                if (result.valueOf(reg).state == State::OVERDEFINED) return;
                if (auto* phi = dynamic_cast<PhiInst*>(&inst))
                    update(reg, evaluatePhi(*phi, block));
                else
                    update(reg, evaluate(inst, [&](Operand* op) { return lookup(op); }));
            }

          public:
            explicit Solver(Function& f) : function(f) {}
            Result run()
            {
                if (function.blocks.empty()) return result;
                // Build the existing CFG locally: no persistent cache or IR mutation.
                cfg.build(function);
                uses = IRUtils::buildUseSiteMap(function);
                locations = IRUtils::buildInstructionBlockMap(function);
                for (const auto& [reg, inst] : IRUtils::buildDefMap(function))
                    result.values.emplace(reg, Value::unknown());
                for (const auto& arg : function.funcDef->argRegs)
                    if (arg.second && arg.second->getType() == OperandType::REG)
                        result.values[arg.second->getRegNum()] = Value::overdefined();
                activateBlock(function.blocks.begin()->first);

                while (true)
                {
                    while (!work.empty())
                    {
                        Instruction* inst = work.front();
                        work.pop();
                        pending.erase(inst);
                        visit(*inst);
                    }
                    // Conservatively resolve any remaining UNKNOWN definitions in
                    // executable blocks, then propagate again. Never equate undef
                    // with UNKNOWN or treat an unresolved branch as unreachable.
                    bool promoted = false;
                    for (size_t id : result.executableBlocks)
                        for (Instruction* inst : cfg.id2block.at(id)->insts)
                        {
                            Operand* dest = IRUtils::getResultOperand(*inst);
                            if (dest && dest->getType() == OperandType::REG &&
                                result.valueOf(dest->getRegNum()).state == State::UNKNOWN)
                            {
                                update(dest->getRegNum(), Value::overdefined());
                                promoted = true;
                            }
                            if (inst->isTerminator()) break;
                        }
                    if (!promoted) break;
                }
                return std::move(result);
            }

        };
    }
    Result analyze(Function& function) { return Solver(function).run(); }
}
