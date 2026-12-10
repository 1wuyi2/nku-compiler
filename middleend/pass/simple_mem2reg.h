#ifndef __MIDDLEEND_PASS_SIMPLE_MEM2REG_H__
#define __MIDDLEEND_PASS_SIMPLE_MEM2REG_H__

#include <interfaces/middleend/pass.h>
#include <middleend/module/ir_function.h>

namespace ME
{
    class SimpleMem2RegPass : public FunctionPass
    {
      public:
        SimpleMem2RegPass()  = default;
        ~SimpleMem2RegPass() = default;

        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif  // __MIDDLEEND_PASS_SIMPLE_MEM2REG_H__
