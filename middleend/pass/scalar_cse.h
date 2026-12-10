#ifndef __MIDDLEEND_PASS_SCALAR_CSE_H__
#define __MIDDLEEND_PASS_SCALAR_CSE_H__

#include <interfaces/middleend/pass.h>
#include <middleend/module/ir_function.h>

namespace ME
{
    class ScalarCSEPass : public FunctionPass
    {
      public:
        ScalarCSEPass()  = default;
        ~ScalarCSEPass() = default;

        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif  // __MIDDLEEND_PASS_SCALAR_CSE_H__
