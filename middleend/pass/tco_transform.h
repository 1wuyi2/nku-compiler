#ifndef __MIDDLEEND_PASS_TCO_TRANSFORM_H__
#define __MIDDLEEND_PASS_TCO_TRANSFORM_H__

#include <interfaces/middleend/pass.h>
#include <middleend/module/ir_function.h>

namespace ME
{
    class TCOPass : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}
#endif
