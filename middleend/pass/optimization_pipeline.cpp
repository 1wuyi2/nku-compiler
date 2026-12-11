#include <middleend/pass/optimization_pipeline.h>
#include <middleend/pass/eliminate_unreachable.h>
#include <middleend/pass/simple_mem2reg.h>
#include <middleend/pass/sccp_transform.h>
#include <middleend/pass/tco_transform.h>
#include <middleend/pass/unify_return.h>
#include <middleend/pass/gvn.h>
#include <middleend/pass/gcm.h>
#include <middleend/pass/scalar_cse.h>
#include <middleend/pass/dce.h>

namespace ME
{
    void O1OptimizationPipeline::runOnFunction(Function& function)
    {
        EliminateUnreachablePass eliminateUnreachable;
        Mem2RegPass              mem2Reg;
        SCCPPass                 sccp;
        TCOPass                  tco;
        UnifyReturnPass          unifyReturn;
        GVNPass                  gvn;
        GCMPass                  gcm;
        ScalarCSEPass            scalarCSE;
        DCEPass                  dce;

        eliminateUnreachable.runOnFunction(function);
        mem2Reg.runOnFunction(function);
        sccp.runOnFunction(function);
        tco.runOnFunction(function);
        unifyReturn.runOnFunction(function);
        gvn.runOnFunction(function);
        gcm.runOnFunction(function);
        scalarCSE.runOnFunction(function);
        dce.runOnFunction(function);
    }

    void O1OptimizationPipeline::runOnModule(Module& module)
    {
        for (Function* function : module.functions) runOnFunction(*function);
    }
}  // namespace ME
