#ifndef __MIDDLEEND_PASS_ANALYSIS_FUNCTION_EFFECTS_H__
#define __MIDDLEEND_PASS_ANALYSIS_FUNCTION_EFFECTS_H__

#include <middleend/module/ir_module.h>
#include <middleend/pass/analysis/alias_analysis.h>
#include <map>
#include <set>
#include <string>

namespace ME::Analysis
{
    // Whole-object effects; offsets within globals/parameters are intentionally
    // not tracked across calls. Parameter indices refer to the IR signature.
    struct MemoryEffects
    {
        bool unknown = false;
        std::set<std::string> globals;
        std::set<size_t> parameters;
        bool empty() const;
        bool operator==(const MemoryEffects& other) const;
    };

    struct FunctionEffectSummary
    {
        MemoryEffects reads, writes;
        bool observable = false;
        bool unstable = false;
        bool isPure() const;
        bool operator==(const FunctionEffectSummary& other) const;
    };

    // Module snapshot. Build after the earlier function passes and discard
    // after any mutation that can change effects. No cached IR ownership.
    class FunctionEffects
    {
      private:
        std::map<std::string, Function*> definitions;
        std::map<std::string, FunctionEffectSummary> summaries;
        FunctionEffectSummary callSummary(const CallInst& call) const;

      public:
        explicit FunctionEffects(Module& module);
        FunctionEffectSummary getSummary(const std::string& function) const;
        // Only suitable for eliminating a later identical call in the same
        // basic block after an earlier call returned. Not a termination proof,
        // not permission to speculate or delete the first call.
        bool canReuseCall(const CallInst& call) const;
        ModRefResult queryCallModRef(const CallInst& call, MemoryLocation location,
                                     const AliasAnalysis& callerAA) const;
    };
}
#endif
