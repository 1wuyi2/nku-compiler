#ifndef __MIDDLEEND_PASS_MEMORY_CSE_H__
#define __MIDDLEEND_PASS_MEMORY_CSE_H__

#include <middleend/pass/analysis/function_effects.h>

namespace ME
{
    // Basic-block-local redundancy elimination. Construct effect summaries
    // after all earlier function passes have finished.
    class MemoryCSEPass
    {
      public:
        void runOnModule(Module& module);
        void runOnFunction(Function& function, const Analysis::FunctionEffects& effects);
    };
}
#endif
