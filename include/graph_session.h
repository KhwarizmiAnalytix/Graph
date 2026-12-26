// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <any>
#include <memory>
#include <vector>

#include "common/graph_export.h"
#include "dependency_graph.h"
#include "graph_executor.h"
#include "graph_types.h"

namespace xgraph
{

/**
 * @brief Input values and results for one graph, brought up to date on
 * demand.
 *
 * The graph describes the computation; a session holds the values. Its input
 * nodes (graph_builder::add_input) get theirs from set_input(), and
 * evaluate() then computes what the requested nodes need and the session does
 * not have yet:
 *
 * @code
 * graph_session base(g, executor);
 * base.set_input(quote, 0.021);
 * base.evaluate({price});
 *
 * graph_session bumped = base;       // shares every result computed so far
 * bumped.set_input(quote, 0.022);    // drops what depends on the quote
 * bumped.evaluate({price});          // recomputes only that
 * @endcode
 *
 * Copying a session copies pointers, not results, so one session per scenario
 * is cheap and scenarios share all results that do not depend on what they
 * changed. Copies are independent of each other afterwards.
 *
 * A result is reused until one of its inputs is set again, so node work must
 * be a pure function of its inputs. Version stamps play no part here; they
 * belong to graph_executor::run_incremental().
 *
 * The executor must outlive the session. A session is not thread-safe, and
 * must not be evaluated from inside a node that runs on the same executor.
 */
class XGRAPH_VISIBILITY graph_session
{
public:
    XGRAPH_API graph_session(std::shared_ptr<const dependency_graph> g, graph_executor& executor);

    /**
     * @brief Sets the value of an input node and drops every result computed
     * from the previous one.
     *
     * Returns false, and does nothing, if `input` is not an input node.
     */
    XGRAPH_API bool set_input(node_id input, std::any value);

    /**
     * @brief Computes `targets` and whatever they need that is missing.
     *
     * If a node fails, or an input it needs has no value, the nodes that
     * depend on it are skipped, and the status reports the first such node.
     * Everything that succeeded is kept, so the next evaluate() computes only
     * the rest. Fails without running anything if a target is outside the
     * graph.
     */
    XGRAPH_API graph_execution_status evaluate(const std::vector<node_id>& targets);

    /**
     * @brief The value of a node, or nullptr if the session has none: it was
     * never evaluated, it failed or was skipped, or an input changed since.
     *
     * The pointer is valid until the session drops the value or is destroyed.
     */
    XGRAPH_API const std::any* result(node_id id) const;

    const dependency_graph& graph() const { return *graph_; }

private:
    std::shared_ptr<const dependency_graph> graph_;
    graph_executor*                         executor_;

    // One slot per node, empty if the session has no value for it. A computed
    // node with a value has a value for all its dependencies, because a node
    // runs only after them and set_input() drops everything downstream. Both
    // walks below stop early on the strength of that. Values are shared with
    // copies of the session and never modified.
    std::vector<std::shared_ptr<std::any>> values_;
};

}  // namespace xgraph
