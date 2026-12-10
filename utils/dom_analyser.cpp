#include <dom_analyzer.h>
#include <debug.h>
#include <climits>
#include <functional>
#include <set>

/*
 * Lengauer–Tarjan (LT) 支配计算算法简述
 *
 * 基本概念（针对一张以入口 s 为根的控制流图）：
 * - 支配：若结点 d 在所有从 s 到 u 的路径上都出现，则称 d 支配 u。
 * - 直接支配 idom(u)：在所有“严格支配”（不含 u 本身）的结点中，离 u 最近的那个。
 * - DFS 树 T：从 s 做一次 DFS，得到父亲 parent 与 DFS 进入次序 dfn（本文用 0..n-1 的“次序号”表示）。
 * - 半支配 sdom(u)：满足“从某个结点 v 可以走到 u，且路径上除端点外的所有结点 dfn 都大于 dfn(u)”的所有 v 中，dfn
 * 最小者。 直观理解：sdom(u) 是一类“绕过更小 dfn 的点”到达 u 的最早可能起点，它是计算 idom 的关键桥梁。
 *
 * LT 的两条核心公式（以 DFS 序回溯顺序计算）：
 * - sdom(u) = min{ v | v 是 u 的前驱且 dfn(v) < dfn(u) } 与 { sdom(eval(p)) | p 是 u 的前驱且 dfn(p) > dfn(u) }
 * 的最小者。 其中 eval/Link 由并查集维护，用于在“沿 DFS 树向上压缩”的同时，记录路径上的“最小祖先”。
 * - idom(u) = ( sdom(u) == sdom(eval(u)) ? sdom(u) : idom(eval(u)) )，并最终做一遍链压缩。
 *
 * 算法主流程：
 * 1) 从虚拟源（连接所有入口）出发做 DFS：分配 dfn，记录 parent，并建立 work 数组映射（block <-> dfn）。
 * 2) 自底向上（逆 DFS 序）遍历每个结点 u：
 *    - 用上一行公式合并“前驱中更小 dfn 候选”与“经由非树边的候选（通过 eval(p) 转为半支配者域）”，得到 sdom(u)。
 *    - 将 u Link 到其 parent，并把 u 插入 parent 的“半支配孩子集合”中，便于下一步求 idom。
 *    - 处理 parent 的半支配孩子集合：依据 sdom(mn[v]) 是否等于 parent 来判定 idom(v) 为 parent 或 mn[v]。
 * 3) 再做一次按 DFS 序的“idom 链压缩”，得到最终的直接支配者数组 imm_dom。
 * 4) 用 imm_dom 构建支配树 dom_tree；随后按每条边 u->v，沿着 idom 链把 v 加入从 u 到 idom(v) 之间结点的支配边界
 * dom_frontier。
 *
 * 备注：当 reverse=true 时，构造反图并以“所有出口”的虚拟源进行同样流程，即可计算“后支配”（post-dominator）。
 *
 * 对外结果不包含虚拟源；不可达结点的 idom 保持为 -1。
 */

using namespace std;

DomAnalyzer::DomAnalyzer() {}

void DomAnalyzer::solve(const vector<vector<int>>& graph, const vector<int>& entry_points, bool reverse)
{
    if (graph.size() > static_cast<size_t>(INT_MAX)) ERROR("Dominator graph has too many nodes: %zu", graph.size());
    const int node_count = static_cast<int>(graph.size());

    const int           virtual_source = node_count;
    vector<vector<int>> working_graph;

    if (!reverse)
    {
        working_graph = graph;
        working_graph.emplace_back();
    }
    else
    {
        working_graph.resize(node_count + 1);
        for (int u = 0; u < node_count; ++u)
        {
            for (int v : graph[u])
            {
                if (v < 0 || v >= node_count) ERROR("Dominator graph edge %d -> %d has an invalid target", u, v);
                working_graph[v].push_back(u);
            }
        }
    }

    set<int> unique_entries;
    for (int entry : entry_points)
    {
        if (entry < 0 || entry >= node_count) ERROR("Dominator analysis has invalid entry block %d", entry);
        if (unique_entries.insert(entry).second) working_graph[virtual_source].push_back(entry);
    }

    build(working_graph, node_count + 1, virtual_source);
}

void DomAnalyzer::build(const vector<vector<int>>& working_graph, int node_count, int virtual_source)
{
    vector<vector<int>> backward_edges(node_count);
    for (int block = 0; block < node_count; ++block)
    {
        for (int successor : working_graph[block])
        {
            if (successor < 0 || successor >= node_count)
                ERROR("Dominator graph edge %d -> %d has an invalid target", block, successor);
            backward_edges[successor].push_back(block);
        }
    }

    const int real_node_count = virtual_source;
    dom_tree.assign(real_node_count, {});
    dom_frontier.assign(real_node_count, {});
    imm_dom.assign(real_node_count, -1);
    dom_tree_in.assign(real_node_count, -1);
    dom_tree_out.assign(real_node_count, -1);

    int                 dfs_count = 0;
    vector<int>         block_to_dfs(node_count, 0);
    vector<int>         dfs_to_block(node_count + 1, -1);
    vector<int>         parent(node_count, -1);
    vector<int>         semi_dom(node_count);
    vector<int>         ancestor(node_count, -1);
    vector<int>         label(node_count);
    vector<int>         internal_idom(node_count, -1);
    vector<vector<int>> buckets(node_count);

    for (int block = 0; block < node_count; ++block)
    {
        semi_dom[block] = block;
        label[block]    = block;
    }

    // DFS 编号从 1 开始，0 专门表示尚未访问。
    function<void(int)> dfs = [&](int block) {
        block_to_dfs[block]     = ++dfs_count;
        dfs_to_block[dfs_count] = block;
        for (int successor : working_graph[block])
        {
            if (block_to_dfs[successor] != 0) continue;
            parent[successor] = block;
            dfs(successor);
        }
    };
    dfs(virtual_source);

    // Tarjan Eval/Link：压缩祖先链时同步维护半支配编号最小的标签。
    function<void(int)> compress = [&](int block) {
        const int block_ancestor = ancestor[block];
        if (block_ancestor == -1 || ancestor[block_ancestor] == -1) return;

        compress(block_ancestor);
        if (block_to_dfs[semi_dom[label[block_ancestor]]] < block_to_dfs[semi_dom[label[block]]])
            label[block] = label[block_ancestor];
        ancestor[block] = ancestor[block_ancestor];
    };

    auto eval = [&](int block) {
        if (ancestor[block] == -1) return label[block];
        compress(block);
        return label[block];
    };

    // 虚拟源的 DFS 编号为 1，逆序处理其余所有可达结点。
    for (int dfs_id = dfs_count; dfs_id >= 2; --dfs_id)
    {
        const int block = dfs_to_block[dfs_id];
        for (int predecessor : backward_edges[block])
        {
            if (block_to_dfs[predecessor] == 0) continue;
            const int candidate = eval(predecessor);
            if (block_to_dfs[semi_dom[candidate]] < block_to_dfs[semi_dom[block]])
                semi_dom[block] = semi_dom[candidate];
        }

        buckets[semi_dom[block]].push_back(block);
        ancestor[block] = parent[block];

        auto& parent_bucket = buckets[parent[block]];
        for (int bucket_node : parent_bucket)
        {
            const int candidate        = eval(bucket_node);
            internal_idom[bucket_node] = semi_dom[candidate] == semi_dom[bucket_node] ? parent[block] : candidate;
        }
        parent_bucket.clear();
    }

    for (int dfs_id = 2; dfs_id <= dfs_count; ++dfs_id)
    {
        const int block = dfs_to_block[dfs_id];
        if (internal_idom[block] != semi_dom[block]) internal_idom[block] = internal_idom[internal_idom[block]];
    }
    internal_idom[virtual_source] = virtual_source;

    // 去掉虚拟源。直接受虚拟源支配的实际结点成为支配森林的根。
    vector<int> roots;
    for (int block = 0; block < real_node_count; ++block)
    {
        if (block_to_dfs[block] == 0) continue;

        const int idom = internal_idom[block];
        if (idom == virtual_source)
        {
            imm_dom[block] = block;
            roots.push_back(block);
        }
        else
        {
            imm_dom[block] = idom;
            dom_tree[idom].push_back(block);
        }
    }

    // DF_local：自环必须显式加入自身；根结点的 idom==自身不能掩盖该情况。
    for (int block = 0; block < real_node_count; ++block)
    {
        if (imm_dom[block] == -1) continue;
        for (int successor : working_graph[block])
        {
            if (successor >= real_node_count || imm_dom[successor] == -1) continue;
            if (successor == block || imm_dom[successor] != block) dom_frontier[block].insert(successor);
        }
    }

    // DF_up：自底向上合并支配树孩子的支配边界。
    function<void(int)> build_frontier = [&](int block) {
        for (int child : dom_tree[block])
        {
            build_frontier(child);
            for (int frontier_node : dom_frontier[child])
            {
                if (frontier_node == block || imm_dom[frontier_node] != block)
                    dom_frontier[block].insert(frontier_node);
            }
        }
    };
    for (int root : roots) build_frontier(root);

    int                 dom_tree_clock  = 0;
    function<void(int)> number_dom_tree = [&](int block) {
        dom_tree_in[block] = dom_tree_clock++;
        for (int child : dom_tree[block]) number_dom_tree(child);
        dom_tree_out[block] = dom_tree_clock;
    };
    for (int root : roots) number_dom_tree(root);
}

void DomAnalyzer::clear()
{
    dom_tree.clear();
    dom_frontier.clear();
    imm_dom.clear();
    dom_tree_in.clear();
    dom_tree_out.clear();
}

bool DomAnalyzer::isReachable(int block) const
{
    return block >= 0 && static_cast<size_t>(block) < imm_dom.size() && imm_dom[block] != -1;
}

bool DomAnalyzer::dominates(int dominator, int block) const
{
    if (!isReachable(dominator) || !isReachable(block)) return false;
    return dom_tree_in[dominator] <= dom_tree_in[block] && dom_tree_out[block] <= dom_tree_out[dominator];
}
