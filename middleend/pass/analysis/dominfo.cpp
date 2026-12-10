#include <middleend/pass/analysis/dominfo.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/analysis/cfg.h>
#include <dom_analyzer.h>
#include <debug.h>
#include <climits>

namespace ME::Analysis
{
    DomInfo::DomInfo() { domAnalyzer = new DomAnalyzer(); }

    DomInfo::~DomInfo() { delete domAnalyzer; }

    void DomInfo::build(CFG& cfg)
    {
        domAnalyzer->clear();
        if (cfg.G_id.size() > static_cast<size_t>(INT_MAX))
            ERROR("Function CFG has too many block slots: %zu", cfg.G_id.size());

        std::vector<std::vector<int>> graph_int;
        graph_int.resize(cfg.G_id.size());
        for (size_t i = 0; i < cfg.G_id.size(); ++i)
        {
            for (size_t successor : cfg.G_id[i])
            {
                if (successor > static_cast<size_t>(INT_MAX))
                    ERROR("CFG edge from block %zu has an oversized target %zu", i, successor);
                graph_int[i].push_back(static_cast<int>(successor));
            }
        }

        if (!cfg.func || cfg.func->blocks.empty())
        {
            domAnalyzer->solve(graph_int, {}, false);
            return;
        }

        // Function 以 blocks 容器中的首块表示入口；从 Function 本身取得入口，
        // 避免根据 CFG 的稀疏编号另外猜测固定的块号。
        const size_t entryId = cfg.func->blocks.begin()->first;
        if (cfg.id2block.find(entryId) == cfg.id2block.end())
            ERROR("Function entry block %zu is missing from its CFG", entryId);
        if (entryId > static_cast<size_t>(INT_MAX)) ERROR("Function entry block ID %zu is too large", entryId);

        std::vector<int> entryPoints = {static_cast<int>(entryId)};
        domAnalyzer->solve(graph_int, entryPoints, false);
    }

    bool DomInfo::isReachable(size_t blockId) const
    {
        return blockId <= static_cast<size_t>(INT_MAX) && domAnalyzer->isReachable(static_cast<int>(blockId));
    }

    bool DomInfo::dominates(size_t dominator, size_t blockId) const
    {
        if (dominator > static_cast<size_t>(INT_MAX) || blockId > static_cast<size_t>(INT_MAX)) return false;
        return domAnalyzer->dominates(static_cast<int>(dominator), static_cast<int>(blockId));
    }

    template <>
    DomInfo* Manager::get<DomInfo>(Function& func)
    {
        if (auto* cached = getCached<DomInfo>(func)) return cached;

        auto* cfg = get<CFG>(func);

        auto* domInfo = new DomInfo();
        domInfo->build(*cfg);
        cache<DomInfo>(func, domInfo);
        return domInfo;
    }
}  // namespace ME::Analysis
