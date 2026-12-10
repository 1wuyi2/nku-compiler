#ifndef __MIDDLEEND_PASS_GVN_H__
#define __MIDDLEEND_PASS_GVN_H__

#include <interfaces/middleend/pass.h>
#include <middleend/module/ir_function.h>

namespace ME
{
    class GVNPass : public FunctionPass
    {
      public:
        GVNPass()  = default;
        ~GVNPass() = default;

        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif  // __MIDDLEEND_PASS_GVN_H__
