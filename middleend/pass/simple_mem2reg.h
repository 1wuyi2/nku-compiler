#ifndef __MIDDLEEND_PASS_SIMPLE_MEM2REG_H__
#define __MIDDLEEND_PASS_SIMPLE_MEM2REG_H__

#include <interfaces/middleend/pass.h>
#include <middleend/module/ir_function.h>

namespace ME
{
    class Mem2RegPass : public FunctionPass
    {
      public:
        Mem2RegPass()  = default;
        ~Mem2RegPass() = default;

        void runOnFunction(Function& function) override;
    };

    using SimpleMem2RegPass = Mem2RegPass;
}  // namespace ME

#endif  // __MIDDLEEND_PASS_SIMPLE_MEM2REG_H__
