// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "common/xgraph_export.h"
#include "xgraph_completion.h"
#include "xgraph_types.h"

namespace xgraph
{

class xgraph_builder;

/**
 * @brief Immutable dependency DAG, produced by xgraph_builder::build().
 *
 * Holds each node's name and work, its edges in both directions, and a
 * topological order and priorities computed once at build time. Edges are
 * packed flat with 32-bit ids (a graph is capped at 2^32 nodes and edges), so
 * that the scheduler walks contiguous memory.
 */
class XGRAPH_VISIBILITY xgraph_dependency_graph
{
public:
    struct node
    {
        std::string     name_;
        node_work       work_;
        async_node_work async_work_;
    };

    std::size_t node_count() const { return nodes_.size(); }

    /// Identity assigned at build time. Two graphs never share an id.
    graph_id id() const { return id_; }

    /// Handle for `id` on this graph. Does not check that `id` is in range.
    node_handle handle(node_id id) const { return node_handle{id_, id}; }

    const node& node_at(node_id id) const { return nodes_[id]; }

    /// Whether the node is an input: it computes nothing, and xgraph_session
    /// supplies its value (see xgraph_builder::add_input).
    bool is_input(node_id id) const
    {
        return !nodes_[id].work_ && !nodes_[id].async_work_ && dependency_count(id) == 0;
    }

    /// Nodes in an order where every dependency appears before its dependents.
    const std::vector<node_id>& topological_order() const { return topological_order_; }

    ///@{
    /**
     * @brief A node's successors, or its dependencies in the order
     * xgraph_builder::depends_on declared them, which is the order of its
     * work's inputs.
     */
    std::span<const std::uint32_t> successor_range(node_id id) const
    {
        return {succ_.data() + succ_offsets_[id], succ_.data() + succ_offsets_[id + 1]};
    }

    std::span<const std::uint32_t> dependency_range(node_id id) const
    {
        return {dep_.data() + dep_offsets_[id], dep_.data() + dep_offsets_[id + 1]};
    }
    ///@}

    /// Number of dependencies per node (in-degree), derived from the CSR.
    std::uint32_t dependency_count(node_id id) const
    {
        return dep_offsets_[id + 1] - dep_offsets_[id];
    }

    /**
     * @brief Bottom-level priority of a node: the length (in nodes) of the
     * longest chain from it to a sink, computed at build time.
     *
     * A higher value means the node is on a longer critical path, so the
     * executor's ready queue should run it sooner. Nodes with no successors
     * (sinks) have priority 1; each other node is 1 + max over successors.
     */
    std::uint32_t priority(node_id id) const { return priority_[id]; }

private:
    friend class xgraph_builder;

    xgraph_dependency_graph(graph_id id,
        std::vector<node>            nodes,
        std::vector<node_id>         topological_order,
        std::vector<std::uint32_t>   succ_offsets,
        std::vector<std::uint32_t>   succ,
        std::vector<std::uint32_t>   dep_offsets,
        std::vector<std::uint32_t>   dep,
        std::vector<std::uint32_t>   priority)
        : id_(id), nodes_(std::move(nodes)), topological_order_(std::move(topological_order)),
          succ_offsets_(std::move(succ_offsets)), succ_(std::move(succ)),
          dep_offsets_(std::move(dep_offsets)), dep_(std::move(dep)), priority_(std::move(priority))
    {
    }

    graph_id             id_ = 0;
    std::vector<node>    nodes_;
    std::vector<node_id> topological_order_;

    // CSR adjacency (32-bit ids). Offsets arrays have node_count()+1 entries.
    std::vector<std::uint32_t> succ_offsets_;
    std::vector<std::uint32_t> succ_;
    std::vector<std::uint32_t> dep_offsets_;
    std::vector<std::uint32_t> dep_;

    // Bottom-level (critical-path) priority per node.
    std::vector<std::uint32_t> priority_;
};

}  // namespace xgraph
