// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#pragma once

#include <any>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "common/xgraph_export.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_types.h"

namespace xgraph
{

/**
 * @brief Construction-time options for xgraph_executor.
 *
 * number_of_threads: how many threads run nodes.
 *   - 0 (the default) means std::thread::hardware_concurrency(), clamped to at
 *     least 1.
 *   - 1 runs everything on the calling thread.
 *
 * The thread that evaluates works too, so number_of_threads counts that
 * thread. A node may run on the calling thread, which then needs enough stack
 * for it.
 *
 * on_node_event: optional hook told when each node starts and how it ends,
 * with the run's identifier, so that a log can tell concurrent runs apart. A
 * node that is skipped or cancelled gets one event and never starts. It is
 * called on the thread running the node, from several threads at once, and
 * must not modify graph state. Whatever it throws is swallowed. The hook runs
 * outside the scheduler lock.
 *
 * submit: by default the other number_of_threads - 1 threads belong to the
 * executor. Set it to borrow another library's threads instead. It receives a
 * callable to run on another thread, now or later. A run finishes even if the
 * callable never runs, is run at once, or submit throws, because the calling
 * thread does the work.
 *
 * concurrency_budget: optional shared cap on helper threads across executors.
 * Calling threads still participate, so a nested evaluation can always
 * advance. Helpers take a slot from the budget before they start.
 *
 * max_inflight_async: how many async nodes may be launched and not yet
 * finished. 0 means no limit. Extra async nodes wait until one finishes.
 * The slot is reserved before the node launches, so concurrent workers
 * cannot overshoot the limit.
 */
class xgraph_concurrency_budget
{
public:
    XGRAPH_API explicit xgraph_concurrency_budget(int max_helpers);

    XGRAPH_API bool try_acquire();
    XGRAPH_API void release();

    XGRAPH_API int max_helpers() const { return max_helpers_; }

private:
    int        max_helpers_ = 0;
    int        used_        = 0;
    std::mutex mutex_;
};

struct xgraph_executor_options
{
    int number_of_threads = 0;

    std::function<void(const xgraph_node_event&)> on_node_event;

    std::function<void(std::function<void()>)> submit;

    std::shared_ptr<xgraph_concurrency_budget> concurrency_budget;

    int max_inflight_async = 0;
};

/// Options of xgraph_session::evaluate().
struct xgraph_evaluate_options
{
    /// Call stop.cancel(), from any thread, to end the evaluation early.
    xgraph_cancel_token stop;

    /// Keep only the targets (and the inputs): every other result computed by
    /// this evaluation is freed once its last consumer has read it.
    bool keep_only_targets = false;

    /// Identifies this run in node events; 0 assigns a number.
    std::uint64_t run_id = 0;
};

/**
 * @brief The threads that xgraph_session::evaluate() runs nodes on.
 *
 * Each run keeps its own ready nodes, ordered by each node's bottom-level
 * (critical-path) priority, so nodes on a longer chain to a sink are started
 * before side branches. The threads are shared by all runs: a free thread
 * takes the most urgent node of one run and then turns to the next, so that no
 * run starves another. A thread that finishes a node goes on with that run's
 * most urgent ready node and wakes others only for what is left over. The
 * calling thread works on its own run only.
 *
 * A node's work_ may throw. The executor fails that node instead of letting
 * the exception escape a thread, and skips every node that depends, directly
 * or transitively, on it -- see xgraph_execution_status. An async node is
 * finished only after its device_completion is complete and the launching
 * worker has finished its bookkeeping; a failed wait skips dependents the
 * same way. After launch, the CPU worker is free to run other ready nodes.
 * Completion waiters do not occupy those CPU workers.
 *
 * Thread safety: sessions on one executor may be evaluated from several
 * threads at once, and from inside a node of another run on it. Node work and
 * hooks must then be safe to call concurrently. The executor must not be
 * destroyed while an evaluation is in progress.
 */
class XGRAPH_VISIBILITY xgraph_executor
{
public:
    XGRAPH_API explicit xgraph_executor(xgraph_executor_options options = {});
    XGRAPH_API ~xgraph_executor();

private:
    friend class xgraph_session;

    // Per-run state, kept alive by shared_ptr so a completion callback cannot
    // outlive it.
    struct run_state;

    // The list of runs with ready nodes, shared by all threads.
    struct scheduler;

    // Runs the nodes flagged in `missing`, whose other dependencies must have
    // a value in `values`, and stores the results of those that succeed there.
    xgraph_execution_status run(const xgraph_dependency_graph& g,
        const std::vector<char>&                               missing,
        std::vector<std::shared_ptr<std::any>>&                values,
        const std::vector<node_id>&                            targets,
        const xgraph_evaluate_options&                         options);

    xgraph_executor_options options_;

    // Held by shared_ptr because a callable given to submit may run after the
    // executor is gone.
    std::shared_ptr<scheduler> scheduler_;

    // The executor's own threads, or null if it has none. Declared last so it
    // is destroyed first, joining the threads before anything they use. Its
    // type stays in xgraph_executor.cpp, so that no consumer needs Parallel.
    struct worker_pool;
    std::unique_ptr<worker_pool> queue_;

    // Runs completion waiters so helper threads stay free for CPU nodes.
    struct completion_pool;
    std::unique_ptr<completion_pool> completions_;
};

}  // namespace xgraph
