// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <any>
#include <memory>
#include <vector>

#include "common/xgraph_export.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_executor.h"
#include "xgraph_types.h"

namespace xgraph
{

/**
 * @brief Input values and results for one graph, brought up to date on
 * demand.
 *
 * The graph describes the computation; a session holds the values. Its input
 * nodes (xgraph_builder::add_input) get theirs from set_input(), and
 * evaluate() then computes what the requested nodes need and the session does
 * not have yet:
 *
 * @code
 * xgraph_session base(g, executor);
 * base.set_input(load, 100.0);
 * base.evaluate({deflection});
 *
 * xgraph_session heavier = base;       // shares every result computed so far
 * heavier.set_input(load, 120.0);      // drops what depends on the load
 * heavier.evaluate({deflection});      // recomputes only that
 * @endcode
 *
 * Copying a session copies pointers, not results, so one session per scenario
 * is cheap and scenarios share all results that do not depend on what they
 * changed. Copies are independent of each other afterwards and may be
 * evaluated on different threads at once, sharing one executor.
 *
 * A result is reused until one of its inputs is set again, so node work must
 * be a pure function of its inputs.
 *
 * The executor must outlive the session, unless evaluate() is given another
 * executor that outlives that call. One session is not thread-safe.
 */
class XGRAPH_VISIBILITY xgraph_session
{
public:
    XGRAPH_API xgraph_session(
        std::shared_ptr<const xgraph_dependency_graph> g, xgraph_executor& executor);

    /**
     * @brief Sets the value of an input node and drops every result computed
     * from the previous one.
     *
     * Returns false, and does nothing, if `input` is not an input node.
     */
    XGRAPH_API bool set_input(node_id input, std::any value);

    /// Same as set_input(node_id), but rejects a handle from another graph.
    XGRAPH_API bool set_input(node_handle input, std::any value);

    /// One input update for set_inputs().
    struct input_update
    {
        node_id  node_ = 0;
        std::any value_;
    };

    /**
     * @brief Sets several inputs, then drops every result that depends on any
     * of them, in one invalidation pass.
     *
     * Returns false and changes nothing if any id is not an input of this
     * graph. Duplicate ids keep the last value.
     */
    XGRAPH_API bool set_inputs(const std::vector<input_update>& updates);

    /**
     * @brief Computes `targets` and whatever they need that is missing.
     *
     * If a node fails, or an input it needs has no value, the nodes that
     * depend on it are skipped, and the status reports every such node.
     * Everything that succeeded is kept (unless options.keep_only_targets), so
     * the next evaluate() computes only the rest. Fails without running
     * anything if a target is outside the graph.
     */
    XGRAPH_API xgraph_execution_status evaluate(
        const std::vector<node_id>& targets, const xgraph_evaluate_options& options = {});

    /// Evaluates on `executor` instead of the executor given at construction.
    XGRAPH_API xgraph_execution_status evaluate(xgraph_executor& executor,
        const std::vector<node_id>&                              targets,
        const xgraph_evaluate_options&                           options = {});

    /**
     * @brief The value of a node, or nullptr if the session has none: it was
     * never evaluated, it failed or was skipped, or an input changed since.
     *
     * The pointer is valid until the session drops the value or is destroyed.
     */
    XGRAPH_API const std::any* result(node_id id) const;

    const xgraph_dependency_graph& graph() const { return *graph_; }

    /// Handle for `id` on this session's graph.
    node_handle handle(node_id id) const { return graph_->handle(id); }

private:
    xgraph_execution_status evaluate_with(xgraph_executor& executor,
        const std::vector<node_id>&                        targets,
        const xgraph_evaluate_options&                     options);

    std::shared_ptr<const xgraph_dependency_graph> graph_;
    xgraph_executor*                               executor_;

    // One slot per node, empty if the session has no value for it. Values are
    // shared with copies of the session and never modified.
    //
    // Unless released_ is set, a computed node with a value has a value for all
    // its dependencies, because a node runs only after them and set_input()
    // drops everything downstream; set_input() then stops at the first empty
    // slot. keep_only_targets breaks that, so it walks everything downstream.
    std::vector<std::shared_ptr<std::any>> values_;
    bool                                   released_ = false;
};

}  // namespace xgraph
