#ifndef __MIDDLEEND_PASS_TCO_H__
#define __MIDDLEEND_PASS_TCO_H__

#include <middleend/module/ir_function.h>
#include <string>
#include <vector>

namespace ME::TCO
{
    // Non-owning references, valid until the function IR changes.
    struct TailSite
    {
        Block* block;
        CallInst* call;
        RetInst* ret;
    };

    struct Result
    {
        bool eligible = false;
        std::string reason;
        std::vector<TailSite> sites;
    };

    // Read-only analysis. Run after unreachable cleanup, mem2reg and SCCP,
    // but before UnifyReturn changes call/ret pairs into branches and phis.
    Result analyze(Function& function);
}
#endif
