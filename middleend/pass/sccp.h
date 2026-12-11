#ifndef __MIDDLEEND_PASS_SCCP_H__
#define __MIDDLEEND_PASS_SCCP_H__

#include <middleend/pass/sccp_value.h>
#include <middleend/module/ir_function.h>
#include <map>
#include <set>
#include <utility>

namespace ME::SCCP
{
    using Edge = std::pair<size_t, size_t>;

    // Analysis-only result. Operand lifetimes are managed by OperandFactory.
    struct Result
    {
        std::map<size_t, Value> values;
        std::set<size_t> executableBlocks;
        std::set<Edge> executableEdges;

        Value valueOf(size_t reg) const;
        bool isBlockExecutable(size_t block) const;
        bool isEdgeExecutable(size_t from, size_t to) const;
    };

    Result analyze(Function& function);
}
#endif
