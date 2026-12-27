// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <any>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "xgraph_dependency_graph.h"
#include "xgraph_session.h"
#include "xgraph_types.h"

namespace xgraph
{

/// Prints a node's session value for the viewer. Empty means "present, unprinted".
using xgraph_value_printer = std::function<std::string(node_id, const std::any&)>;

/**
 * @brief Snapshot of a graph, a session and recorded execution events.
 *
 * Built only from the public XGraph API, so any program can dump a trace for
 * the viewer without changing the library. Node events arrive from several
 * threads; the recorder serializes them and stamps each with microseconds
 * since the first event of the current run.
 */
class xgraph_trace
{
public:
    void clear();

    void capture_graph(const xgraph_dependency_graph& graph);

    void capture_session(const xgraph_session& session, const xgraph_value_printer& print = {});

    /// Clears events and starts a new run. `run_id` 0 lets the executor assign one.
    void begin_run(std::uint64_t run_id, std::vector<node_id> targets);

    /// Hook for xgraph_executor_options::on_node_event.
    std::function<void(const xgraph_node_event&)> recorder();

    void end_run(const xgraph_execution_status& status);

    std::string to_json(bool pretty = true) const;

    bool write(const std::string& path, bool pretty = true) const;

    /// Chrome Trace / Perfetto event array for the recorded runs.
    std::string to_chrome_trace(bool pretty = true) const;

    const xgraph_dependency_graph* graph() const { return graph_; }

private:
    struct captured_node
    {
        node_id              id_ = 0;
        std::string          name_;
        bool                 input_    = false;
        std::uint32_t        priority_ = 0;
        std::vector<node_id> dependencies_;
        std::vector<node_id> successors_;
        bool                 has_value_ = false;
        std::string          value_;
    };

    struct captured_event
    {
        std::int64_t      t_us_   = 0;
        std::uint64_t     run_id_ = 0;
        node_id           node_   = 0;
        std::string       name_;
        xgraph_node_state state_ = xgraph_node_state::started;
        std::string       message_;
    };

    struct captured_run
    {
        std::uint64_t                    run_id_ = 0;
        std::vector<node_id>             targets_;
        std::string                      status_;
        std::string                      message_;
        bool                             has_failed_node_ = false;
        node_id                          failed_node_     = 0;
        std::vector<captured_event>      events_;
        std::vector<xgraph_node_outcome> outcomes_;
        std::vector<std::int64_t>        duration_us_;
    };

    const xgraph_dependency_graph* graph_ = nullptr;
    std::vector<captured_node>     nodes_;
    std::vector<node_id>           topological_order_;
    std::vector<node_id>           inputs_;
    std::vector<node_id>           sinks_;
    std::size_t                    edge_count_   = 0;
    std::uint32_t                  longest_path_ = 0;

    captured_run              run_;
    std::vector<captured_run> previous_runs_;
    mutable std::mutex        mutex_;
    std::int64_t              t0_us_   = 0;
    bool                      have_t0_ = false;
};

}  // namespace xgraph
