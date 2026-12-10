#ifndef __MIDDLEEND_PASS_OPTIMIZATION_PIPELINE_H__
#define __MIDDLEEND_PASS_OPTIMIZATION_PIPELINE_H__

#include <interfaces/middleend/pass.h>
#include <middleend/module/ir_module.h>

namespace ME
{
    class O1OptimizationPipeline : public ModulePass
    {
      public:
        O1OptimizationPipeline()  = default;
        ~O1OptimizationPipeline() = default;

        void runOnModule(Module& module) override;
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif  // __MIDDLEEND_PASS_OPTIMIZATION_PIPELINE_H__
