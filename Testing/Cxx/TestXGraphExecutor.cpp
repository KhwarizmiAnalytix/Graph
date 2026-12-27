// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include <any>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "XGraphTest.h"
#include "XGraphTestRun.h"
#include "xgraph_builder.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_executor.h"
#include "xgraph_session.h"
#include "xgraph_types.h"

using namespace xgraph;

// Diamond graph: A produces 2, B = A*10, C = A*100, D = B + C.
// Exercises both the fan-out (B and C both depend on A) and fan-in (D
// depends on both B and C, in the order they were declared) data flow.
TEST(XGraphExecutor, diamond_graph_combines_dependency_results)
{
    xgraph_builder builder;

    const node_id a =
        builder.add_node("A", [](const std::vector<std::any>&) -> std::any { return 2; });
    const node_id b = builder.add_node("B",
        [](const std::vector<std::any>& inputs) -> std::any
        { return std::any_cast<int>(inputs[0]) * 10; });
    const node_id c = builder.add_node("C",
        [](const std::vector<std::any>& inputs) -> std::any
        { return std::any_cast<int>(inputs[0]) * 100; });
    const node_id d = builder.add_node("D",
        [](const std::vector<std::any>& inputs) -> std::any
        { return std::any_cast<int>(inputs[0]) + std::any_cast<int>(inputs[1]); });

    builder.depends_on(b, a).depends_on(c, a).depends_on(d, b).depends_on(d, c);

    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    xgraph_executor                       executor;
    std::unordered_map<node_id, std::any> results;
    const xgraph_execution_status         status = xgraph_test::run_all(executor, g, results);

    ASSERT_TRUE(status.ok());
    ASSERT_EQ(results.size(), 4U);
    EXPECT_EQ(std::any_cast<int>(results.at(a)), 2);
    EXPECT_EQ(std::any_cast<int>(results.at(b)), 20);
    EXPECT_EQ(std::any_cast<int>(results.at(c)), 200);
    EXPECT_EQ(std::any_cast<int>(results.at(d)), 220);
}

// D depends on C then B (depends_on(d, c) called before depends_on(d, b)),
// even though B was add_node()'d before C (b < c as node ids). D's inputs
// must arrive in declared depends_on() order -- [C's result, B's result] --
// not in ascending dependency node_id order. Regression test for the input-
// ordering bug caught in review: xgraph_executor used to rebuild each node's
// dependency list by scanning ids 0..count-1, which silently reversed this
// case.
TEST(XGraphExecutor, dependency_inputs_arrive_in_declared_order)
{
    xgraph_builder builder;

    const node_id a = builder.add_node(
        "A", [](const std::vector<std::any>&) -> std::any { return std::string("unused"); });
    const node_id b = builder.add_node(
        "B", [](const std::vector<std::any>&) -> std::any { return std::string("B"); });
    const node_id c = builder.add_node(
        "C", [](const std::vector<std::any>&) -> std::any { return std::string("C"); });
    const node_id d = builder.add_node("D",
        [](const std::vector<std::any>& inputs) -> std::any
        { return std::any_cast<std::string>(inputs[0]) + std::any_cast<std::string>(inputs[1]); });

    (void)a;
    builder.depends_on(d, c).depends_on(d, b);  // declared C-then-B, not id order

    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    xgraph_executor                       executor;
    std::unordered_map<node_id, std::any> results;
    ASSERT_TRUE(xgraph_test::run_all(executor, g, results).ok());

    EXPECT_EQ(std::any_cast<std::string>(results.at(d)), "CB");
}

// A set of independent (no edges between them) nodes should all run and
// produce correct, independent results -- no assertion on wall-clock
// overlap, only on correctness (timing assertions are flaky under CI).
TEST(XGraphExecutor, independent_nodes_all_run_correctly)
{
    xgraph_builder       builder;
    std::vector<node_id> ids;
    constexpr int        kNodeCount = 16;
    ids.reserve(static_cast<std::size_t>(kNodeCount));
    for (int i = 0; i < kNodeCount; ++i)
    {
        ids.push_back(builder.add_node("n" + std::to_string(i),
            [i](const std::vector<std::any>&) -> std::any { return i * i; }));
    }

    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    xgraph_executor                       executor;
    std::unordered_map<node_id, std::any> results;
    ASSERT_TRUE(xgraph_test::run_all(executor, g, results).ok());

    ASSERT_EQ(results.size(), static_cast<std::size_t>(kNodeCount));
    for (int i = 0; i < kNodeCount; ++i)
    {
        EXPECT_EQ(std::any_cast<int>(results.at(ids[static_cast<std::size_t>(i)])), i * i);
    }
}

// Same independent-node graph, run with a multi-threaded executor: results
// must stay correct regardless of how many worker threads actually run it.
TEST(XGraphExecutor, multi_threaded_executor_still_produces_correct_results)
{
    xgraph_builder       builder;
    std::vector<node_id> ids;
    constexpr int        kNodeCount = 16;
    ids.reserve(static_cast<std::size_t>(kNodeCount));
    for (int i = 0; i < kNodeCount; ++i)
    {
        ids.push_back(builder.add_node("n" + std::to_string(i),
            [i](const std::vector<std::any>&) -> std::any { return i * i; }));
    }

    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/8});
    std::unordered_map<node_id, std::any> results;
    ASSERT_TRUE(xgraph_test::run_all(executor, g, results).ok());

    ASSERT_EQ(results.size(), static_cast<std::size_t>(kNodeCount));
    for (int i = 0; i < kNodeCount; ++i)
    {
        EXPECT_EQ(std::any_cast<int>(results.at(ids[static_cast<std::size_t>(i)])), i * i);
    }
}

TEST(XGraphExecutor, single_node_graph_runs)
{
    xgraph_builder builder;
    const node_id  a = builder.add_node(
        "A", [](const std::vector<std::any>&) -> std::any { return std::string("done"); });

    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    xgraph_executor                       executor;
    std::unordered_map<node_id, std::any> results;
    ASSERT_TRUE(xgraph_test::run_all(executor, g, results).ok());

    ASSERT_EQ(results.size(), 1U);
    EXPECT_EQ(std::any_cast<std::string>(results.at(a)), "done");
}

// A throwing node is reported through the returned status, identified by
// node id, instead of escaping the worker thread (which would otherwise
// call std::terminate() -- see xgraph_executor.h's class doc comment).
TEST(XGraphExecutor, throwing_node_reports_node_failed)
{
    xgraph_builder builder;
    const node_id  a = builder.add_node(
        "A", [](const std::vector<std::any>&) -> std::any { throw std::runtime_error("boom"); });

    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    xgraph_executor                       executor;
    std::unordered_map<node_id, std::any> results;
    const xgraph_execution_status         status = xgraph_test::run_all(executor, g, results);

    ASSERT_FALSE(status.ok());
    EXPECT_EQ(status.code(), xgraph_execution_status_code::node_failed);
    EXPECT_EQ(status.failed_node(), a);
    EXPECT_NE(status.message().find("boom"), std::string::npos);
}

// A node depending on a failed node must not run its own work_ at all.
TEST(XGraphExecutor, dependent_of_failed_node_is_skipped)
{
    xgraph_builder   builder;
    std::atomic<int> dependent_run_count{0};

    const node_id a = builder.add_node(
        "A", [](const std::vector<std::any>&) -> std::any { throw std::runtime_error("boom"); });
    const node_id b = builder.add_node("B",
        [&dependent_run_count](const std::vector<std::any>&) -> std::any
        {
            ++dependent_run_count;
            return {};
        });
    builder.depends_on(b, a);

    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    xgraph_executor                       executor;
    std::unordered_map<node_id, std::any> results;
    const xgraph_execution_status         status = xgraph_test::run_all(executor, g, results);

    ASSERT_FALSE(status.ok());
    EXPECT_EQ(status.failed_node(), a);
    EXPECT_EQ(dependent_run_count.load(), 0);
    // Both nodes still get an entry (empty) in the results map.
    ASSERT_EQ(results.size(), 2U);
}

// Cancel after the source has entered work_ but before it returns, so the
// dependent is still unstarted and the status reports cancelled. Handshake
// instead of sleeping: a wall-clock wait can lose the race when the test
// thread is delayed past the source node's finish.
TEST(XGraphExecutor, cancel_skips_unstarted_nodes)
{
    xgraph_builder builder;

    std::atomic<int>        started{0};
    std::mutex              mu;
    std::condition_variable cv;
    bool                    slow_entered = false;
    bool                    slow_release = false;

    const node_id slow      = builder.add_node("slow",
        [&](const std::vector<std::any>&) -> std::any
        {
            ++started;
            {
                const std::lock_guard<std::mutex> lock(mu);
                slow_entered = true;
            }
            cv.notify_all();
            {
                std::unique_lock<std::mutex> lock(mu);
                cv.wait(lock, [&] { return slow_release; });
            }
            return 1;
        });
    const node_id dependent = builder.add_node("dependent",
        [&started](const std::vector<std::any>&) -> std::any
        {
            ++started;
            return 2;
        });
    builder.depends_on(dependent, slow);

    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    xgraph_executor         executor(xgraph_executor_options{/*number_of_threads=*/2});
    xgraph_session          session(g, executor);
    xgraph_evaluate_options options;
    auto                    future =
        std::async(std::launch::async, [&] { return session.evaluate({dependent}, options); });

    // Unblock the source even if an assertion fires, so the worker cannot stay
    // parked on the condition variable while the future destructor waits.
    struct release_guard
    {
        std::mutex&              mu;
        std::condition_variable& cv;
        bool&                    slow_release;
        ~release_guard()
        {
            {
                const std::lock_guard<std::mutex> lock(mu);
                slow_release = true;
            }
            cv.notify_all();
        }
    };

    {
        release_guard guard{mu, cv, slow_release};
        {
            std::unique_lock<std::mutex> lock(mu);
            ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return slow_entered; }));
        }
        options.stop.cancel();
    }

    const xgraph_execution_status status = future.get();
    ASSERT_FALSE(status.ok());
    EXPECT_EQ(status.code(), xgraph_execution_status_code::cancelled);
    // The slow node ran; the dependent was skipped.
    EXPECT_EQ(started.load(), 1);
}

// The first run of a fresh executor must already use every requested worker.
// The nodes wait for each other, so they can only all meet when as many of
// them run at once as there are threads. Repeated, because the pool grows
// asynchronously and a short worker count was a race.
TEST(XGraphExecutor, first_run_uses_every_requested_thread)
{
    constexpr int kThreads   = 4;
    constexpr int kExecutors = 20;

    for (int attempt = 0; attempt < kExecutors; ++attempt)
    {
        std::mutex              mu;
        std::condition_variable cv;
        int                     entered = 0;
        std::atomic<int>        met{0};

        xgraph_builder builder;
        for (int i = 0; i < kThreads; ++i)
        {
            builder.add_node("rendezvous",
                [&](const std::vector<std::any>&) -> std::any
                {
                    std::unique_lock<std::mutex> lock(mu);
                    ++entered;
                    cv.notify_all();
                    if (cv.wait_for(
                            lock, std::chrono::seconds(5), [&] { return entered == kThreads; }))
                    {
                        ++met;
                    }
                    return {};
                });
        }

        std::shared_ptr<xgraph_dependency_graph> g;
        ASSERT_TRUE(builder.build(g).ok());

        xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/kThreads});
        std::unordered_map<node_id, std::any> results;
        ASSERT_TRUE(xgraph_test::run_all(executor, g, results).ok());
        ASSERT_EQ(met.load(), kThreads) << "executor " << attempt;
    }
}

namespace
{

/// A result whose copy throws while *armed_ is set. Moves never throw.
struct fragile_payload
{
    explicit fragile_payload(const std::atomic<bool>* armed) : armed_(armed) {}
    fragile_payload(const fragile_payload& other) : armed_(other.armed_)
    {
        if (armed_->load())
        {
            throw std::runtime_error("payload copy failed");
        }
    }
    fragile_payload(fragile_payload&&) noexcept        = default;
    fragile_payload& operator=(const fragile_payload&) = delete;
    fragile_payload& operator=(fragile_payload&&)      = delete;
    ~fragile_payload()                                 = default;

    const std::atomic<bool>* armed_;
};

}  // namespace

// Handing a dependency's result to its consumer copies it. A copy that throws
// fails the consumer, whose work never runs, instead of terminating the
// process from a worker thread. Its own dependents are skipped, and
// independent nodes still run.
TEST(XGraphExecutor, throwing_input_copy_fails_the_consumer)
{
    const std::atomic<bool> armed{true};
    std::atomic<int>        consumer_runs{0};

    xgraph_builder builder;
    const node_id  source  = builder.add_node("source",
        [&armed](const std::vector<std::any>&) -> std::any
        { return std::any(std::in_place_type<fragile_payload>, &armed); });
    const auto     consume = [&consumer_runs](const std::vector<std::any>&) -> std::any
    {
        ++consumer_runs;
        return 1;
    };
    const node_id consumer   = builder.add_node("consumer", consume);
    const node_id downstream = builder.add_node("downstream", consume);
    const node_id independent =
        builder.add_node("independent", [](const std::vector<std::any>&) -> std::any { return 7; });
    builder.depends_on(consumer, source);
    builder.depends_on(downstream, consumer);

    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/2});
    xgraph_session  session(g, executor);
    const auto      status = session.evaluate({downstream, independent});

    ASSERT_FALSE(status.ok());
    EXPECT_EQ(status.code(), xgraph_execution_status_code::node_failed);
    EXPECT_EQ(status.failed_node(), consumer);
    EXPECT_NE(status.message().find("payload copy failed"), std::string::npos);
    EXPECT_EQ(consumer_runs.load(), 0);
    EXPECT_NE(session.result(source), nullptr);
    EXPECT_EQ(session.result(consumer), nullptr);
    EXPECT_EQ(session.result(downstream), nullptr);
    ASSERT_NE(session.result(independent), nullptr);
    EXPECT_EQ(std::any_cast<int>(*session.result(independent)), 7);
}

// Events tell when each node starts and how it ends. A node that is skipped
// never starts.
TEST(XGraphExecutor, hooks_surround_every_node_that_runs)
{
    xgraph_builder builder;
    const node_id  good = builder.add_node("good", [](const std::vector<std::any>&) { return 1; });
    const node_id  bad  = builder.add_node(
        "bad", [](const std::vector<std::any>&) -> std::any { throw std::runtime_error("boom"); });
    const node_id skipped =
        builder.add_node("skipped", [](const std::vector<std::any>&) { return 1; });
    builder.depends_on(bad, good).depends_on(skipped, bad);
    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    std::vector<std::string> events;  // one thread, so no lock is needed
    xgraph_executor_options  options;
    options.number_of_threads = 1;
    options.on_node_event     = [&](const xgraph_node_event& e)
    {
        const char* what = e.state_ == xgraph_node_state::started     ? "start "
                           : e.state_ == xgraph_node_state::succeeded ? "done "
                           : e.state_ == xgraph_node_state::failed    ? "failed "
                                                                      : "skipped ";
        events.push_back(what + std::to_string(e.node_) + " " + e.name_);
    };

    xgraph_executor                       executor(options);
    std::unordered_map<node_id, std::any> results;
    EXPECT_EQ(xgraph_test::run_all(executor, g, results).failed_node(), bad);
    EXPECT_EQ(events,
        (std::vector<std::string>{
            "start 0 good", "done 0 good", "start 1 bad", "failed 1 bad", "skipped 2 skipped"}));
}

namespace
{

/// Raises something that is not a std::exception, as foreign code may.
[[noreturn]] void raise_non_standard_exception()
{
    std::rethrow_exception(std::make_exception_ptr(42));
}

}  // namespace

// Whatever a hook throws, the run and its results are unaffected.
TEST(XGraphExecutor, throwing_hooks_do_not_affect_the_run)
{
    xgraph_builder builder;
    const node_id  a = builder.add_node("a", [](const std::vector<std::any>&) { return 20; });
    const node_id  b = builder.add_node(
        "b", [](const std::vector<std::any>& inputs) { return std::any_cast<int>(inputs[0]) + 1; });
    builder.depends_on(b, a);
    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    for (const bool standard : {true, false})
    {
        xgraph_executor_options options;
        options.on_node_event = [standard](const xgraph_node_event&)
        {
            if (standard)
            {
                throw std::runtime_error("hook");
            }
            raise_non_standard_exception();
        };

        xgraph_executor                       executor(options);
        std::unordered_map<node_id, std::any> results;
        ASSERT_TRUE(xgraph_test::run_all(executor, g, results).ok());
        EXPECT_EQ(std::any_cast<int>(results.at(b)), 21);
    }
}

// Work may throw anything; without a what() the message names the node.
TEST(XGraphExecutor, non_standard_exception_fails_the_node_by_name)
{
    xgraph_builder                           builder;
    const node_id                            a = builder.add_node("calibration",
        [](const std::vector<std::any>&) -> std::any { raise_non_standard_exception(); });
    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    xgraph_executor                       executor;
    std::unordered_map<node_id, std::any> results;
    const xgraph_execution_status         status = xgraph_test::run_all(executor, g, results);
    EXPECT_EQ(status.code(), xgraph_execution_status_code::node_failed);
    EXPECT_EQ(status.failed_node(), a);
    EXPECT_NE(status.message().find("\"calibration\""), std::string::npos) << status.message();
}

// The budget caps helper threads only. Each evaluate() caller still runs
// nodes, so two callers can make progress while they share one helper slot.
TEST(XGraphExecutor, shared_concurrency_budget_still_completes)
{
    auto budget = std::make_shared<xgraph_concurrency_budget>(1);

    xgraph_builder builder;
    const node_id  a = builder.add_node("a", [](const node_inputs&) -> std::any { return 1; });
    const node_id  b = builder.add_node("b", [](const node_inputs&) -> std::any { return 2; });
    const node_id  c = builder.add_node(
        "c", [](const node_inputs& in) -> std::any { return in.get<int>(0) + in.get<int>(1); });
    builder.depends_on(c, a).depends_on(c, b);
    std::shared_ptr<xgraph_dependency_graph> graph;
    ASSERT_TRUE(builder.build(graph).ok());

    xgraph_executor_options options;
    options.number_of_threads  = 4;
    options.concurrency_budget = budget;
    xgraph_executor first(options);
    xgraph_executor second(options);
    xgraph_session  left(graph, first);
    xgraph_session  right(graph, second);

    auto one = std::async(std::launch::async, [&] { return left.evaluate({c}); });
    auto two = std::async(std::launch::async, [&] { return right.evaluate({c}); });
    ASSERT_TRUE(one.get().ok());
    ASSERT_TRUE(two.get().ok());
    EXPECT_EQ(std::any_cast<int>(*left.result(c)), 3);
    EXPECT_EQ(std::any_cast<int>(*right.result(c)), 3);
}

TEST(XGraphExecutor, zero_helper_budget_runs_on_the_caller)
{
    auto budget = std::make_shared<xgraph_concurrency_budget>(0);

    xgraph_builder builder;
    const node_id  a = builder.add_node("a", [](const node_inputs&) -> std::any { return 4; });
    const node_id  b =
        builder.add_node("b", [](const node_inputs& in) -> std::any { return in.get<int>(0) + 1; });
    builder.depends_on(b, a);
    std::shared_ptr<xgraph_dependency_graph> graph;
    ASSERT_TRUE(builder.build(graph).ok());

    xgraph_executor_options options;
    options.number_of_threads  = 4;
    options.concurrency_budget = budget;
    xgraph_executor executor(options);
    xgraph_session  session(graph, executor);
    ASSERT_TRUE(session.evaluate({b}).ok());
    EXPECT_EQ(std::any_cast<int>(*session.result(b)), 5);
}
