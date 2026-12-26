// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <any>
#include <memory>
#include <numeric>
#include <unordered_map>
#include <vector>

#include "xgraph_executor.h"
#include "xgraph_session.h"

namespace xgraph_test
{

/// Evaluates every node of `g` once, and copies the results out: one entry per
/// node, empty for a node that failed or was skipped.
inline xgraph::xgraph_execution_status run_all(xgraph::xgraph_executor& executor,
    const std::shared_ptr<xgraph::xgraph_dependency_graph>&             g,
    std::unordered_map<xgraph::node_id, std::any>&                      results)
{
    std::vector<xgraph::node_id> targets(g->node_count());
    std::iota(targets.begin(), targets.end(), xgraph::node_id{0});
    xgraph::xgraph_session session(g, executor);
    auto                   status = session.evaluate(targets);
    results.clear();
    for (const auto id : targets)
    {
        const std::any* value = session.result(id);
        results.emplace(id, value != nullptr ? *value : std::any{});
    }
    return status;
}

}  // namespace xgraph_test
