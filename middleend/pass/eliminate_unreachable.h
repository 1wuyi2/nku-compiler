#ifndef __MIDDLEEND_PASS_ELIMINATE_UNREACHABLE_H__
#define __MIDDLEEND_PASS_ELIMINATE_UNREACHABLE_H__

#include <interfaces/middleend/pass.h>
#include <middleend/module/ir_function.h>
#include <set>

namespace ME
{
    class EliminateUnreachablePass : public FunctionPass
    {
      public:
        EliminateUnreachablePass()  = default;
        ~EliminateUnreachablePass() = default;

        void runOnFunction(Function& function) override;

      private:
        bool removeInstructionsAfterTerminator(Function& function);
        void removeDeadPhiIncoming(Function& function, const std::set<size_t>& deadBlockIds);
        void deleteDeadBlocks(Function& function, const std::set<size_t>& deadBlockIds);
    };
}  // namespace ME

#endif  // __MIDDLEEND_PASS_ELIMINATE_UNREACHABLE_H__
