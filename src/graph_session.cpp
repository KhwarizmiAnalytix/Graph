// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include "graph_session.h"

#include <algorithm>
#include <utility>

namespace xgraph
{

graph_session::graph_session(std::shared_ptr<const dependency_graph> g, graph_executor& executor)
    : graph_(std::move(g)), executor_(&executor), values_(graph_->node_count())
{
}

bool graph_session::set_input(node_id input, std::any value)
{
    if (input >= values_.size() || !graph_->is_input(input))
    {
        return false;
    }

    // Allocate first: nothing below throws, so values_ stays consistent.
    auto                 stored = std::make_shared<std::any>(std::move(value));
    std::vector<node_id> dropped;
    dropped.reserve(values_.size());

    dropped.push_back(input);
    while (!dropped.empty())
    {
        const auto dependents = graph_->successor_range(dropped.back());
        dropped.pop_back();
        for (auto it = dependents.begin; it != dependents.end; ++it)
        {
            // Without a value here there is none further down either.
            if (values_[*it])
            {
                values_[*it].reset();
                dropped.push_back(*it);
            }
        }
    }
    values_[input] = std::move(stored);
    return true;
}

graph_execution_status graph_session::evaluate(const std::vector<node_id>& targets)
{
    const auto invalid = std::find_if(
        targets.begin(), targets.end(), [&](const node_id id) { return id >= values_.size(); });
    if (invalid != targets.end())
    {
        return graph_execution_status::failure(
            *invalid, "graph_session::evaluate(): target node id outside the graph");
    }

    // The targets and their dependencies, transitively, that have no value.
    std::vector<char>    missing(values_.size(), 0);
    std::vector<node_id> pending;
    const auto           require = [&](const node_id id)
    {
        if (!values_[id] && missing[id] == 0)
        {
            missing[id] = 1;
            pending.push_back(id);
        }
    };
    std::for_each(targets.begin(), targets.end(), require);
    if (pending.empty())
    {
        return graph_execution_status::success();
    }
    while (!pending.empty())
    {
        const auto dependencies = graph_->dependency_range(pending.back());
        pending.pop_back();
        std::for_each(dependencies.begin, dependencies.end, require);
    }
    return executor_->run_missing(*graph_, missing, values_);
}

const std::any* graph_session::result(node_id id) const
{
    return id < values_.size() ? values_[id].get() : nullptr;
}

}  // namespace xgraph
