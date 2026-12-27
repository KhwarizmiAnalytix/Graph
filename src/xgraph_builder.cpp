// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include "xgraph_builder.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <numeric>
#include <queue>

namespace xgraph
{

node_id xgraph_builder::add_node(std::string name, node_work work)
{
    const node_id id = nodes_.size();
    nodes_.push_back(pending_node{std::move(name), std::move(work), nullptr});
    return id;
}

node_id xgraph_builder::add_async_node(std::string name, async_node_work work)
{
    const node_id id = nodes_.size();
    nodes_.push_back(pending_node{std::move(name), nullptr, std::move(work)});
    return id;
}

node_id xgraph_builder::add_input(std::string name)
{
    return add_node(std::move(name), nullptr);
}

xgraph_builder& xgraph_builder::depends_on(node_id node, node_id dependency)
{
    edges_.push_back(pending_edge{node, dependency});
    return *this;
}

xgraph_status xgraph_builder::build(std::shared_ptr<xgraph_dependency_graph>& out) const
{
    const std::size_t count = nodes_.size();

    std::vector<std::vector<node_id>> successors(count);
    std::vector<std::vector<node_id>> dependencies(count);
    std::vector<std::size_t>          in_degree(count, 0);
    for (const auto& edge : edges_)
    {
        if (edge.node_ >= count || edge.dependency_ >= count)
        {
            return xgraph_status::failure(xgraph_build_status_code::unknown_node_reference,
                "depends_on() referenced a node id outside the graph");
        }
        successors[edge.dependency_].push_back(edge.node_);
        // edges_ preserves depends_on() call order, so dependencies[node] does
        // too -- this is what node_work's documented input ordering relies on
        // (xgraph_types.h's node_work doc comment).
        dependencies[edge.node_].push_back(edge.dependency_);
        ++in_degree[edge.node_];
    }

    for (node_id id = 0; id < count; ++id)
    {
        if (!nodes_[id].work_ && !nodes_[id].async_work_ && !dependencies[id].empty())
        {
            return xgraph_status::failure(xgraph_build_status_code::missing_work,
                "node \"" + nodes_[id].name_ + "\" has dependencies but no work");
        }
    }

    std::queue<node_id> ready;
    for (node_id id = 0; id < count; ++id)
    {
        if (in_degree[id] == 0)
        {
            ready.push(id);
        }
    }

    std::vector<node_id> topological_order;
    topological_order.reserve(count);
    while (!ready.empty())
    {
        const node_id id = ready.front();
        ready.pop();
        topological_order.push_back(id);

        for (const node_id successor : successors[id])
        {
            if (--in_degree[successor] == 0)
            {
                ready.push(successor);
            }
        }
    }

    if (topological_order.size() != count)
    {
        return xgraph_status::failure(xgraph_build_status_code::cycle_detected,
            "xgraph_builder::build(): dependency edges contain a cycle");
    }

    std::vector<xgraph_dependency_graph::node> built_nodes;
    built_nodes.reserve(count);
    for (node_id id = 0; id < count; ++id)
    {
        built_nodes.push_back({nodes_[id].name_, nodes_[id].work_, nodes_[id].async_work_});
    }

    // Pack the edges flat for the scheduler.
    std::vector<std::uint32_t> succ_offsets(count + 1, 0);
    std::vector<std::uint32_t> dep_offsets(count + 1, 0);
    for (node_id id = 0; id < count; ++id)
    {
        succ_offsets[id + 1] = succ_offsets[id] + static_cast<std::uint32_t>(successors[id].size());
        dep_offsets[id + 1] = dep_offsets[id] + static_cast<std::uint32_t>(dependencies[id].size());
    }
    std::vector<std::uint32_t> succ(succ_offsets[count]);
    std::vector<std::uint32_t> dep(dep_offsets[count]);
    for (node_id id = 0; id < count; ++id)
    {
        std::uint32_t s = succ_offsets[id];
        for (const node_id target : successors[id])
        {
            succ[s++] = static_cast<std::uint32_t>(target);
        }
        std::uint32_t d = dep_offsets[id];
        for (const node_id source : dependencies[id])
        {
            dep[d++] = static_cast<std::uint32_t>(source);
        }
    }

    // Bottom-level (critical-path) priority: 1 + max over successors, sinks = 1.
    // Computed on the reverse topological order so each successor's priority is
    // already final when its predecessors are visited.
    std::vector<std::uint32_t> priority(count, 1);
    std::for_each(topological_order.rbegin(),
        topological_order.rend(),
        [&](const node_id id)
        {
            priority[id] = std::accumulate(successors[id].begin(),
                successors[id].end(),
                std::uint32_t{1},
                [&](std::uint32_t current, const node_id target)
                { return std::max(current, priority[target] + 1); });
        });

    static std::atomic<graph_id> last_graph_id{0};
    const graph_id               id = last_graph_id.fetch_add(1, std::memory_order_relaxed) + 1;

    out = std::shared_ptr<xgraph_dependency_graph>(new xgraph_dependency_graph(id,
        std::move(built_nodes),
        std::move(topological_order),
        std::move(succ_offsets),
        std::move(succ),
        std::move(dep_offsets),
        std::move(dep),
        std::move(priority)));
    return xgraph_status::success();
}

}  // namespace xgraph
