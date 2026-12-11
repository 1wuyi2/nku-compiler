#ifndef __MIDDLEEND_PASS_SCCP_TRANSFORM_H__
#define __MIDDLEEND_PASS_SCCP_TRANSFORM_H__

#include <interfaces/middleend/pass.h>
#include <middleend/module/ir_function.h>

namespace ME
{
    class SCCPPass : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}
#endif
