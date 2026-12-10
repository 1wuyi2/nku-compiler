#ifndef __UTILS_DOM_ANALYZER_H__
#define __UTILS_DOM_ANALYZER_H__

#include <vector>
#include <set>

class DomAnalyzer
{
  public:
    std::vector<std::vector<int>> dom_tree;
    std::vector<std::set<int>>    dom_frontier;
    std::vector<int>              imm_dom;

  public:
    DomAnalyzer();

  public:
    // 使用 Lengauer-Tarjan 算法计算支配/后支配信息。
    // 不可达结点的 imm_dom 为 -1；移除内部虚拟入口后，每棵树的根支配者为自身。
    void solve(const std::vector<std::vector<int>>& graph, const std::vector<int>& entry_points, bool reverse = false);
    void clear();

    bool isReachable(int block) const;
    // 支配树 DFS 区间查询，包含“结点支配自身”的情况。
    bool dominates(int dominator, int block) const;

  private:
    std::vector<int> dom_tree_in;
    std::vector<int> dom_tree_out;

    void build(const std::vector<std::vector<int>>& working_graph, int node_count, int virtual_source);
};

#endif  // __UTILS_DOM_ANALYZER_H__
