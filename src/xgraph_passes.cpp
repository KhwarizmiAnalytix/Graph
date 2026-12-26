// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include "xgraph_passes.h"

#include <cstdint>

namespace xgraph
{

namespace xgraph_passes
{

std::vector<char> ancestor_set(const xgraph_dependency_graph& g, const std::vector<node_id>& sinks)
{
    const std::size_t    count = g.node_count();
    std::vector<char>    keep(count, 0);
    std::vector<node_id> stack;
    stack.reserve(count);

    for (const node_id sink : sinks)
    {
        if (sink < count && !keep[sink])
        {
            keep[sink] = 1;
            stack.push_back(sink);
        }
    }

    // Depth-first walk over dependencies (the transpose edges). The graph is
    // frozen, so this is a plain reachability pass -- O(V + E).
    while (!stack.empty())
    {
        const node_id id = stack.back();
        stack.pop_back();
        const auto deps = g.dependency_range(id);
        for (const node_id dep : deps)
        {
            if (!keep[dep])
            {
                keep[dep] = 1;
                stack.push_back(dep);
            }
        }
    }
    return keep;
}

std::vector<std::uint32_t> consumer_counts(
    const xgraph_dependency_graph& g, const std::vector<char>& scheduled)
{
    const std::size_t          count = g.node_count();
    std::vector<std::uint32_t> consumers(count, 0);
    for (node_id id = 0; id < count; ++id)
    {
        if (!scheduled[id])
        {
            continue;
        }
        const auto succs = g.successor_range(id);
        for (const node_id successor : succs)
        {
            if (scheduled[successor])
            {
                ++consumers[id];
            }
        }
    }
    return consumers;
}

}  // namespace xgraph_passes

}  // namespace xgraph
