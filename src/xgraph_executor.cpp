// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include "xgraph_executor.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <exception>
#include <list>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include "include/tools/threaded_callback_queue.h"
#include "xgraph_passes.h"

namespace xgraph
{

/// The task queue of ThirdParty/Parallel. It is compiled into XGraph under a
/// name of its own (see src/CMakeLists.txt).
struct xgraph_executor::worker_pool : threaded_callback_queue
{
};

namespace
{

/// Resolves xgraph_executor_options::number_of_threads: 0 means "use the
/// hardware", clamped to at least one worker.
int resolve_thread_count(int requested)
{
    if (requested > 0)
    {
        return requested;
    }
    const unsigned int hw = std::thread::hardware_concurrency();
    return hw == 0 ? 1 : static_cast<int>(hw);
}

/// Runs an observation hook, swallowing any exception it throws so a bad
/// hook cannot kill a thread. Kept in one place so the intentional empty catch
/// is suppressed only here.
template <class Call> void run_hook_safely(const Call& call)
{
    try
    {
        call();
    }
    catch (const std::exception& e)
    {
        // Observation hooks must not kill a thread; swallowing is the intended
        // behavior. Reference the exception so the catch is not empty
        // (bugprone-empty-catch).
        (void)e;
    }
    catch (...)
    {
        // Non-std::exception throw from a hook; same swallowing rationale.
        // A no-op statement keeps this catch non-empty for the linter.
        int swallowed = 0;
        (void)swallowed;
    }
}

}  // namespace

// Per-run state, owned by the thread that started the run. Other threads touch
// it only while one of its nodes is unfinished.
struct xgraph_executor::run_state
{
    struct ready_item
    {
        std::uint32_t priority;
        node_id       id;
        bool          operator<(const ready_item& other) const { return priority < other.priority; }
    };

    /// Schedules the nodes flagged in `missing`. The values they read from
    /// outside the run are shared, not copied.
    run_state(const xgraph_dependency_graph&          graph,
        const std::vector<char>&                      missing,
        const std::vector<std::shared_ptr<std::any>>& values,
        const std::vector<node_id>&                   targets,
        const xgraph_evaluate_options&                evaluate_options,
        const xgraph_executor_options&                executor_options)
        : g(graph), options(executor_options), scheduled(missing), stop(evaluate_options.stop),
          run_id(evaluate_options.run_id), remaining(graph.node_count(), 0),
          results(graph.node_count()), state(graph.node_count(), 0)
    {
        const std::size_t count = g.node_count();
        for (node_id id = 0; id < count; ++id)
        {
            if (!scheduled[id])
            {
                continue;
            }
            ++total_to_run;
            for (const node_id dependency : g.dependency_range(id))
            {
                if (scheduled[dependency])
                {
                    ++remaining[id];
                }
                else
                {
                    results[dependency] = values[dependency];
                }
            }
        }

        if (evaluate_options.keep_only_targets)
        {
            kept.assign(count, 0);
            for (const node_id id : targets)
            {
                kept[id] = 1;
            }
            const std::vector<std::uint32_t> counts = xgraph_passes::consumer_counts(g, scheduled);
            consumers_left = std::vector<std::atomic<std::uint32_t>>(count);
            for (node_id id = 0; id < count; ++id)
            {
                consumers_left[id].store(counts[id], std::memory_order_relaxed);
            }
        }

        // Allocate now, so that queueing a ready node cannot throw.
        ready_heap.reserve(total_to_run);
    }

    void emit(node_id id, xgraph_node_state what, const std::exception_ptr& error = nullptr) const
    {
        if (!options.on_node_event)
        {
            return;
        }
        run_hook_safely(
            [&] { options.on_node_event({run_id, id, g.node_at(id).name_, what, error}); });
    }

    /// Marks a node as having no result and reports it.
    void set_outcome(node_id id,
        xgraph_node_state    what,
        std::exception_ptr   error   = nullptr,
        std::string          message = {})
    {
        state[id] = static_cast<char>(what);
        emit(id, what, error);
        const std::lock_guard<std::mutex> lock(outcome_mutex);
        outcomes.push_back({id, what, std::move(error), std::move(message)});
    }

    void fail(node_id id, const std::string& message)
    {
        set_outcome(id,
            xgraph_node_state::failed,
            std::make_exception_ptr(std::runtime_error(message)),
            message);
    }

    /// Runs a node's work. An exception fails the node instead of escaping the
    /// thread.
    void invoke(node_id id);

    void execute_node(node_id id);

    /// Outcome of the run, once every node has finished.
    xgraph_execution_status status()
    {
        std::sort(outcomes.begin(),
            outcomes.end(),
            [](const xgraph_node_outcome& a, const xgraph_node_outcome& b)
            { return a.node_ < b.node_; });
        const auto first  = std::find_if(outcomes.begin(),
            outcomes.end(),
            [](const xgraph_node_outcome& o) { return o.state_ == xgraph_node_state::failed; });
        auto       result = stop.cancelled() ? xgraph_execution_status::cancelled("run cancelled")
                            : first != outcomes.end()
                                ? xgraph_execution_status::failure(first->node_, first->message_)
                                : xgraph_execution_status::success();
        return std::move(result).with_outcomes(std::move(outcomes));
    }

    const xgraph_dependency_graph& g;
    const xgraph_executor_options& options;

    // Which nodes this run executes, and how many there are.
    const std::vector<char>& scheduled;
    std::size_t              total_to_run = 0;

    xgraph_cancel_token stop;
    std::uint64_t       run_id;

    // Unfinished dependencies per node; a node becomes ready at zero. Guarded
    // by scheduler::mutex_, like the members below marked so.
    std::vector<std::uint32_t> remaining;

    // The result of each node that succeeded, and of the dependencies read
    // from outside the run.
    std::vector<std::shared_ptr<std::any>> results;

    // Per node, 0 or the xgraph_node_state that left it without a result, so
    // that dependents are skipped. Each element is written by the one thread
    // that ran the node, before its successors are released under
    // scheduler::mutex_, and read by them only afterwards.
    std::vector<char> state;

    // For keep_only_targets; both empty otherwise. `kept` marks the targets,
    // and consumers_left counts the reads still to come of each result. Atomic
    // because sibling consumers run concurrently.
    std::vector<char>                       kept;
    std::vector<std::atomic<std::uint32_t>> consumers_left;

    // Ready nodes, a heap with the highest bottom-level priority first.
    // Guarded by scheduler::mutex_.
    std::vector<ready_item> ready_heap;

    // Finished nodes; the run is done when this reaches total_to_run. Guarded
    // by scheduler::mutex_.
    std::size_t completed = 0;

    // Where the calling thread waits for work or for the end of the run.
    std::condition_variable caller_cv;

    // This run's place in scheduler::ready_runs_, kept in `parked` while it has
    // no ready node, so that listing it cannot throw.
    std::list<run_state*>           parked{this};
    std::list<run_state*>::iterator place  = parked.begin();
    bool                            listed = false;

    std::mutex                       outcome_mutex;
    std::vector<xgraph_node_outcome> outcomes;
};

void xgraph_executor::run_state::invoke(node_id id)
{
    const auto&       node         = g.node_at(id);
    const auto        dependencies = g.dependency_range(id);
    const node_inputs inputs(g, id, dependencies.data(), dependencies.size(), results.data());

    emit(id, xgraph_node_state::started);
    try
    {
        results[id] = std::make_shared<std::any>(node.work_(inputs));
    }
    catch (const std::exception& e)
    {
        set_outcome(id, xgraph_node_state::failed, std::current_exception(), e.what());
        return;
    }
    catch (...)
    {
        set_outcome(id,
            xgraph_node_state::failed,
            std::current_exception(),
            "unknown exception in node \"" + node.name_ + "\"");
        return;
    }
    emit(id, xgraph_node_state::succeeded);
}

void xgraph_executor::run_state::execute_node(node_id id)
{
    // Skip if any dependency has no result, or if cancelled.
    bool       skip         = false;
    bool       cancelled    = false;
    const auto dependencies = g.dependency_range(id);
    for (const node_id dependency : dependencies)
    {
        const auto what = static_cast<xgraph_node_state>(state[dependency]);
        skip      = skip || what == xgraph_node_state::failed || what == xgraph_node_state::skipped;
        cancelled = cancelled || what == xgraph_node_state::cancelled;
    }

    if (skip)
    {
        set_outcome(id, xgraph_node_state::skipped);
    }
    else if (cancelled || stop.cancelled())
    {
        set_outcome(id, xgraph_node_state::cancelled);
    }
    else if (g.is_input(id))
    {
        fail(id, "input \"" + g.node_at(id).name_ + "\" has no value");
    }
    else
    {
        invoke(id);
    }

    // This node has now consumed its dependencies' results, so release any
    // whose last consumer just ran.
    if (!kept.empty())
    {
        for (const node_id dependency : dependencies)
        {
            // The last fetch_sub synchronizes with all prior ones, so their
            // reads of the result happen before the reset.
            if (scheduled[dependency] && !kept[dependency] &&
                consumers_left[dependency].fetch_sub(1, std::memory_order_acq_rel) == 1)
            {
                results[dependency] = nullptr;
            }
        }
    }
}

/// Shares the threads between runs. A helper is a callable handed to submit_:
/// it runs ready nodes of any run and returns when there are none, so it never
/// holds a thread idle. The thread that started a run works on that run only,
/// which lets a run started inside a node always advance.
struct xgraph_executor::scheduler : std::enable_shared_from_this<xgraph_executor::scheduler>
{
    /// Runs `run` to completion on the calling thread and the helpers.
    void run_to_completion(run_state& run)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        for (node_id id = 0; id < run.g.node_count(); ++id)
        {
            if (run.scheduled[id] && run.remaining[id] == 0)
            {
                push_ready(run, id);
            }
        }
        // The calling thread takes one of them.
        const int wanted = run.ready_heap.empty() ? 0 : reserve_helpers(run.ready_heap.size() - 1);
        lock.unlock();
        start_helpers(wanted);
        lock.lock();

        for (;;)
        {
            run.caller_cv.wait(lock,
                [&run] { return !run.ready_heap.empty() || run.completed == run.total_to_run; });
            if (run.completed == run.total_to_run)
            {
                return;
            }
            work_on(lock, run, pop_ready(run), true);
        }
    }

    /// The body of a helper.
    void help()
    {
        static thread_local const scheduler* helping = nullptr;

        std::unique_lock<std::mutex> lock(mutex_);
        // A submit_ that runs the callable at once, from inside a helper, must
        // not nest one helper in another.
        if (helping != this)
        {
            const scheduler* const outer = helping;
            helping                      = this;
            while (!ready_runs_.empty())
            {
                run_state& run = *ready_runs_.front();
                // Take turns: the next helper looks at another run first.
                ready_runs_.splice(ready_runs_.end(), ready_runs_, ready_runs_.begin());
                work_on(lock, run, pop_ready(run), false);
            }
            helping = outer;
        }
        --helpers_;
    }

    /// Runs `id`, then whatever it makes ready in the same run. Enters and
    /// leaves with `lock` held. Once it has counted the run's last node, it
    /// no longer touches `run`.
    void work_on(std::unique_lock<std::mutex>& lock, run_state& run, node_id id, bool is_caller)
    {
        for (;;)
        {
            lock.unlock();
            run.execute_node(id);
            lock.lock();

            std::size_t added = 0;
            for (const node_id succ : run.g.successor_range(id))
            {
                if (run.scheduled[succ] && --run.remaining[succ] == 0)
                {
                    push_ready(run, succ);
                    ++added;
                }
            }
            if (++run.completed == run.total_to_run)
            {
                if (!is_caller)
                {
                    run.caller_cv.notify_one();
                }
                return;
            }
            if (added == 0)
            {
                return;
            }

            id = pop_ready(run);
            // Wake at most one thread for each node left over.
            std::size_t left = added - 1;
            if (left > 0 && !is_caller)
            {
                run.caller_cv.notify_one();
                --left;
            }
            const int wanted = reserve_helpers(left);
            if (wanted > 0)
            {
                lock.unlock();
                start_helpers(wanted);
                lock.lock();
            }
        }
    }

    void push_ready(run_state& run, node_id id)
    {
        run.ready_heap.push_back({run.g.priority(id), id});
        std::push_heap(run.ready_heap.begin(), run.ready_heap.end());
        if (!run.listed)
        {
            ready_runs_.splice(ready_runs_.end(), run.parked, run.place);
            run.listed = true;
        }
    }

    node_id pop_ready(run_state& run)
    {
        std::pop_heap(run.ready_heap.begin(), run.ready_heap.end());
        const node_id id = run.ready_heap.back().id;
        run.ready_heap.pop_back();
        if (run.ready_heap.empty())
        {
            run.parked.splice(run.parked.end(), ready_runs_, run.place);
            run.listed = false;
        }
        return id;
    }

    int reserve_helpers(std::size_t nodes)
    {
        const int free   = max_helpers_ - helpers_;
        const int wanted = static_cast<int>(std::min(nodes, static_cast<std::size_t>(free)));
        helpers_ += wanted;
        return wanted;
    }

    /// Hands out `count` reserved helpers. Called without mutex_.
    void start_helpers(int count)
    {
        for (int i = 0; i < count; ++i)
        {
            try
            {
                submit_([self = shared_from_this()] { self->help(); });
            }
            catch (...)
            {
                // The calling thread does the work instead.
                const std::lock_guard<std::mutex> lock(mutex_);
                --helpers_;
            }
        }
    }

    std::function<void(std::function<void()>)> submit_;
    int                                        max_helpers_ = 0;

    std::mutex mutex_;
    // Runs that have ready nodes, and helpers submitted but not yet returned.
    // Both guarded by mutex_.
    std::list<run_state*> ready_runs_;
    int                   helpers_ = 0;
};

xgraph_executor::xgraph_executor(xgraph_executor_options options)
    : options_(std::move(options)), scheduler_(std::make_shared<scheduler>())
{
    options_.number_of_threads = resolve_thread_count(options_.number_of_threads);
    scheduler_->max_helpers_   = options_.number_of_threads - 1;
    if (options_.submit)
    {
        scheduler_->submit_ = options_.submit;
    }
    else if (scheduler_->max_helpers_ > 0)
    {
        queue_ = std::make_unique<worker_pool>();
        queue_->set_number_of_threads(scheduler_->max_helpers_);
        scheduler_->submit_ = [pool = queue_.get()](std::function<void()> f)
        { pool->push(std::move(f)); };
    }
}

xgraph_executor::~xgraph_executor() = default;

xgraph_execution_status xgraph_executor::run(const xgraph_dependency_graph& g,
    const std::vector<char>&                                                missing,
    std::vector<std::shared_ptr<std::any>>&                                 values,
    const std::vector<node_id>&                                             targets,
    const xgraph_evaluate_options&                                          options)
{
    static std::atomic<std::uint64_t> last_run_id{0};

    run_state run(g, missing, values, targets, options, options_);
    if (run.run_id == 0)
    {
        run.run_id = last_run_id.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    scheduler_->run_to_completion(run);

    for (node_id id = 0; id < g.node_count(); ++id)
    {
        if (missing[id] && run.state[id] == 0)
        {
            values[id] = std::move(run.results[id]);
        }
    }
    return run.status();
}

}  // namespace xgraph
