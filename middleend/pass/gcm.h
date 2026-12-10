#ifndef __MIDDLEEND_PASS_GCM_H__
#define __MIDDLEEND_PASS_GCM_H__

#include <interfaces/middleend/pass.h>
#include <middleend/module/ir_function.h>

namespace ME
{
    class GCMPass : public FunctionPass
    {
      public:
        GCMPass()  = default;
        ~GCMPass() = default;

        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif  // __MIDDLEEND_PASS_GCM_H__
