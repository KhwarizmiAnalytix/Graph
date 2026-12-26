// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "common/xgraph_export.h"
#include "xgraph_completion.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_types.h"

namespace xgraph
{

/**
 * @brief Incrementally assembles a graph, then validates and freezes it.
 *
 * `add_node`/`depends_on` are named for what they do; depends_on() returns
 * *this, so calls can be chained, and a single `build()` call freezes the
 * graph.
 */
class XGRAPH_VISIBILITY xgraph_builder
{
public:
    /// Registers a node and returns the id used to reference it in depends_on().
    XGRAPH_API node_id add_node(std::string name, node_work work);

    /**
     * @brief Registers a node that may launch device work and return a
     * completion handle.
     *
     * Dependents start only after that handle is complete. A null completion
     * means the node is done when `work` returns. The synchronous `add_node`
     * path is unchanged.
     */
    XGRAPH_API node_id add_async_node(std::string name, async_node_work work);

    /// Registers a node whose value xgraph_session::set_input() supplies.
    /// Running it without a value fails it, like work that throws.
    XGRAPH_API node_id add_input(std::string name);

    /// Declares that `node` must run after `dependency` has completed, and that
    /// `dependency`'s result is passed as one of `node`'s work inputs, in the
    /// order depends_on() was called for `node`.
    XGRAPH_API xgraph_builder& depends_on(node_id node, node_id dependency);

    /**
     * @brief Validates the accumulated nodes/edges and, on success, produces
     * an immutable graph.
     *
     * Runs Kahn's algorithm: repeatedly peels zero-remaining-in-degree nodes
     * into a topological order. A node left over once no more can be peeled
     * means the edges contain a cycle. `out` is left untouched on failure.
     */
    XGRAPH_API xgraph_status build(std::shared_ptr<xgraph_dependency_graph>& out) const;

private:
    struct pending_node
    {
        std::string     name_;
        node_work       work_;
        async_node_work async_work_;
    };

    // (node, dependency) pairs, recorded as-is. node/dependency ids are only
    // validated in build(), so an out-of-range id passed to depends_on() is a
    // graceful build() error instead of undefined behavior at call time.
    struct pending_edge
    {
        node_id node_;
        node_id dependency_;
    };

    std::vector<pending_node> nodes_;
    std::vector<pending_edge> edges_;
};

}  // namespace xgraph
