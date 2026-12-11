#ifndef __MIDDLEEND_PASS_ANALYSIS_ALIAS_ANALYSIS_H__
#define __MIDDLEEND_PASS_ANALYSIS_ALIAS_ANALYSIS_H__

#include <middleend/pass/ir_utils.h>
#include <cstdint>
#include <map>
#include <set>
#include <utility>

namespace ME::Analysis
{
    // MustAlias means equal starting address AND equal known access size.
    // Partial overlap is deliberately represented by MayAlias.
    enum class AliasResult { NoAlias, MayAlias, MustAlias };
    enum class ModRefResult { NoModRef, Ref, Mod, ModRef };
    enum class BaseKind { Unknown, Local, Global, Parameter };

    struct MemoryLocation
    {
        Operand* ptr = nullptr;
        size_t bytes = 0; // zero denotes unknown access size
    };

    struct PointerInfo
    {
        BaseKind kind = BaseKind::Unknown;
        Operand* base = nullptr;
        bool offsetKnown = false;
        int64_t byteOffset = 0;
        // Signed index interpretation depends on the GEP index width.
        using IndexKey = std::pair<DataType, size_t>;
        std::map<IndexKey, int64_t> terms;
    };

    // A function-local analysis snapshot. Construct again after changing
    // pointer definitions or the function signature; do not retain across passes.
    class AliasAnalysis
    {
      private:
        IRUtils::DefMap definitions;
        std::set<size_t> pointerParameters;
        PointerInfo describeImpl(Operand* ptr, std::set<size_t>& visiting) const;

      public:
        explicit AliasAnalysis(Function& function);
        static size_t byteWidth(DataType type);
        PointerInfo describe(Operand* ptr) const;
        AliasResult queryAlias(MemoryLocation a, MemoryLocation b) const;
        AliasResult queryAlias(Operand* a, size_t aBytes, Operand* b, size_t bBytes) const
        {
            return queryAlias({a, aBytes}, {b, bBytes});
        }
        // Calls are conservative barriers here. Stage 7 will provide
        // interprocedural effect summaries to refine these results.
        ModRefResult queryInstModRef(Instruction& inst, MemoryLocation location) const;
    };
}
#endif
