// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <cstdint>
#include <vector>

#include "common/xgraph_export.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_types.h"

namespace xgraph
{

/**
 * @brief Freeze-time passes over a built xgraph_dependency_graph.
 *
 * Once xgraph_builder::build() has frozen the DAG it is stable, so cheap
 * whole-graph analyses can run once and be reused by every execution. This
 * is the FX "freeze-then-optimize" idea from the enhancement plan, kept
 * deliberately small: no IR language, no rewriting of node work -- just
 * reachability (which nodes a requested output actually needs) and the
 * derived liveness information the executor uses to free results.
 *
 * All passes are pure functions of the frozen graph; none mutate it.
 */
namespace xgraph_passes
{
/**
 * @brief Marks every node that is one of `sinks` or a (transitive)
 * dependency of one.
 *
 * Returns a per-node flag vector indexed by node_id. This is the DCE
 * reachability set: nodes not marked are dead with respect to the
 * requested outputs and can be skipped or dropped.
 */
XGRAPH_API std::vector<char> ancestor_set(
    const xgraph_dependency_graph& g, const std::vector<node_id>& sinks);

/**
 * @brief Computes, for each node, how many of its successors are in
 * `scheduled` -- i.e. how many consumers its result still has in a run
 * restricted to that set.
 *
 * The executor uses this for liveness: a node's result slot can be
 * released once this many of its consumers have read it. Nodes not in
 * `scheduled` get 0.
 */
XGRAPH_API std::vector<std::uint32_t> consumer_counts(
    const xgraph_dependency_graph& g, const std::vector<char>& scheduled);

}  // namespace xgraph_passes

}  // namespace xgraph
