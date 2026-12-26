// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include "xgraph_session.h"

#include <algorithm>
#include <utility>

namespace xgraph
{

xgraph_session::xgraph_session(
    std::shared_ptr<const xgraph_dependency_graph> g, xgraph_executor& executor)
    : graph_(std::move(g)), executor_(&executor), values_(graph_->node_count())
{
}

bool xgraph_session::set_input(node_id input, std::any value)
{
    if (input >= values_.size() || !graph_->is_input(input))
    {
        return false;
    }

    // Allocate first: nothing below throws, so values_ stays consistent.
    auto                 stored = std::make_shared<std::any>(std::move(value));
    std::vector<node_id> dropped;
    dropped.reserve(values_.size());
    std::vector<char> visited(released_ ? values_.size() : 0, 0);

    dropped.push_back(input);
    while (!dropped.empty())
    {
        const auto dependents = graph_->successor_range(dropped.back());
        dropped.pop_back();
        for (const node_id dependent : dependents)
        {
            // Without a value here there is none further down either, unless
            // results have been released.
            const bool follow = released_ ? visited[dependent] == 0 : values_[dependent] != nullptr;
            if (follow)
            {
                if (released_)
                {
                    visited[dependent] = 1;
                }
                values_[dependent].reset();
                dropped.push_back(dependent);
            }
        }
    }
    values_[input] = std::move(stored);
    return true;
}

xgraph_execution_status xgraph_session::evaluate(
    const std::vector<node_id>& targets, const xgraph_evaluate_options& options)
{
    const auto invalid = std::find_if(
        targets.begin(), targets.end(), [&](const node_id id) { return id >= values_.size(); });
    if (invalid != targets.end())
    {
        return xgraph_execution_status::invalid_target(
            *invalid, "xgraph_session::evaluate(): target node id outside the graph");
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
        return xgraph_execution_status::success();
    }
    while (!pending.empty())
    {
        const auto dependencies = graph_->dependency_range(pending.back());
        pending.pop_back();
        std::for_each(dependencies.begin(), dependencies.end(), require);
    }
    released_ = released_ || options.keep_only_targets;
    return executor_->run(*graph_, missing, values_, targets, options);
}

const std::any* xgraph_session::result(node_id id) const
{
    return id < values_.size() ? values_[id].get() : nullptr;
}

}  // namespace xgraph
