// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include <any>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "XGraphTest.h"
#include "xgraph_builder.h"
#include "xgraph_completion.h"
#include "xgraph_executor.h"
#include "xgraph_session.h"
#include "xgraph_types.h"

using namespace xgraph;

namespace
{

/// Manual completion used in place of a GPU event. Tests drive ready/fail.
class fake_completion : public device_completion
{
public:
    bool ready() const override
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        return ready_ || failed_;
    }

    void wait() override
    {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return ready_ || failed_; });
        if (failed_)
        {
            throw std::runtime_error(error_);
        }
    }

    void on_complete(std::function<void()> cb) override
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (ready_ || failed_)
        {
            lock.unlock();
            if (cb)
            {
                auto fn = std::move(cb);
                fn();
            }
            return;
        }
        callbacks_.push_back(std::move(cb));
    }

    void complete()
    {
        std::vector<std::function<void()>> callbacks;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            ready_ = true;
            callbacks.swap(callbacks_);
        }
        cv_.notify_all();
        for (auto& cb : callbacks)
        {
            if (cb)
            {
                cb();
            }
        }
    }

    void fail(std::string message)
    {
        std::vector<std::function<void()>> callbacks;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            failed_ = true;
            error_  = std::move(message);
            callbacks.swap(callbacks_);
        }
        cv_.notify_all();
        for (auto& cb : callbacks)
        {
            if (cb)
            {
                cb();
            }
        }
    }

private:
    mutable std::mutex                 mutex_;
    std::condition_variable            cv_;
    bool                               ready_  = false;
    bool                               failed_ = false;
    std::string                        error_;
    std::vector<std::function<void()>> callbacks_;
};

std::shared_ptr<const xgraph_dependency_graph> built(const xgraph_builder& builder)
{
    std::shared_ptr<xgraph_dependency_graph> g;
    EXPECT_TRUE(builder.build(g).ok());
    return g;
}

}  // namespace

TEST(XGraphAsync, async_node_is_not_an_input)
{
    xgraph_builder builder;
    const node_id  gpu = builder.add_async_node(
        "gpu", [](const node_inputs&) -> async_result { return {1, nullptr}; });

    const auto graph = built(builder);
    ASSERT_NE(graph, nullptr);
    EXPECT_FALSE(graph->is_input(gpu));
}

TEST(XGraphAsync, null_completion_finishes_when_work_returns)
{
    xgraph_builder builder;
    const node_id  gpu = builder.add_async_node(
        "gpu", [](const node_inputs&) -> async_result { return {7, nullptr}; });
    const node_id cpu = builder.add_node(
        "cpu", [](const node_inputs& inputs) -> std::any { return inputs.get<int>(0) + 1; });
    builder.depends_on(cpu, gpu);

    const auto      graph = built(builder);
    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/1});
    xgraph_session  session(graph, executor);

    ASSERT_TRUE(session.evaluate({cpu}).ok());
    EXPECT_EQ(std::any_cast<int>(*session.result(gpu)), 7);
    EXPECT_EQ(std::any_cast<int>(*session.result(cpu)), 8);
}

TEST(XGraphAsync, dependent_does_not_start_before_completion)
{
    auto done = std::make_shared<fake_completion>();

    std::mutex              mu;
    std::condition_variable cv;
    bool                    launched  = false;
    bool                    dependent = false;

    xgraph_builder builder;
    const node_id  gpu  = builder.add_async_node("gpu",
        [&](const node_inputs&) -> async_result
        {
            {
                const std::lock_guard<std::mutex> lock(mu);
                launched = true;
            }
            cv.notify_all();
            return {1, done};
        });
    const node_id  next = builder.add_node("next",
        [&](const node_inputs&) -> std::any
        {
            dependent = true;
            return 2;
        });
    builder.depends_on(next, gpu);

    const auto      graph = built(builder);
    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/2});
    xgraph_session  session(graph, executor);
    auto future = std::async(std::launch::async, [&] { return session.evaluate({next}); });

    {
        std::unique_lock<std::mutex> lock(mu);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return launched; }));
    }
    EXPECT_FALSE(dependent);

    done->complete();
    const xgraph_execution_status status = future.get();
    ASSERT_TRUE(status.ok());
    EXPECT_TRUE(dependent);
    EXPECT_EQ(std::any_cast<int>(*session.result(next)), 2);
}

TEST(XGraphAsync, independent_async_nodes_overlap)
{
    auto first  = std::make_shared<fake_completion>();
    auto second = std::make_shared<fake_completion>();

    std::mutex              mu;
    std::condition_variable cv;
    int                     launched = 0;

    xgraph_builder builder;
    const node_id  a = builder.add_async_node("a",
        [&](const node_inputs&) -> async_result
        {
            {
                const std::lock_guard<std::mutex> lock(mu);
                ++launched;
            }
            cv.notify_all();
            return {1, first};
        });
    const node_id  b = builder.add_async_node("b",
        [&](const node_inputs&) -> async_result
        {
            {
                const std::lock_guard<std::mutex> lock(mu);
                ++launched;
            }
            cv.notify_all();
            return {2, second};
        });

    const auto      graph = built(builder);
    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/1});
    xgraph_session  session(graph, executor);
    auto future = std::async(std::launch::async, [&] { return session.evaluate({a, b}); });

    {
        std::unique_lock<std::mutex> lock(mu);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return launched == 2; }));
    }
    EXPECT_FALSE(first->ready());
    EXPECT_FALSE(second->ready());

    first->complete();
    second->complete();
    ASSERT_TRUE(future.get().ok());
    EXPECT_EQ(std::any_cast<int>(*session.result(a)), 1);
    EXPECT_EQ(std::any_cast<int>(*session.result(b)), 2);
}

TEST(XGraphAsync, failed_completion_skips_dependents)
{
    auto done = std::make_shared<fake_completion>();

    std::atomic<int> ran{0};

    xgraph_builder builder;
    const node_id  gpu = builder.add_async_node(
        "gpu", [&](const node_inputs&) -> async_result { return {1, done}; });
    const node_id next  = builder.add_node("next",
        [&](const node_inputs&) -> std::any
        {
            ++ran;
            return 2;
        });
    const node_id other = builder.add_node("other",
        [&](const node_inputs&) -> std::any
        {
            ++ran;
            return 3;
        });
    builder.depends_on(next, gpu);

    const auto      graph = built(builder);
    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/2});
    xgraph_session  session(graph, executor);
    auto future = std::async(std::launch::async, [&] { return session.evaluate({next, other}); });

    done->fail("device failed");
    const xgraph_execution_status status = future.get();
    ASSERT_FALSE(status.ok());
    EXPECT_EQ(status.code(), xgraph_execution_status_code::node_failed);
    EXPECT_EQ(status.failed_node(), gpu);
    EXPECT_EQ(ran.load(), 1);
    EXPECT_EQ(session.result(next), nullptr);
    EXPECT_EQ(std::any_cast<int>(*session.result(other)), 3);
}

TEST(XGraphAsync, mixed_cpu_async_cpu_graph)
{
    auto done = std::make_shared<fake_completion>();

    xgraph_builder builder;
    const node_id  source =
        builder.add_node("source", [](const node_inputs&) -> std::any { return 4; });
    const node_id gpu  = builder.add_async_node("gpu",
        [done](const node_inputs& inputs) -> async_result
        { return {inputs.get<int>(0) * 10, done}; });
    const node_id sink = builder.add_node(
        "sink", [](const node_inputs& inputs) -> std::any { return inputs.get<int>(0) + 1; });
    builder.depends_on(gpu, source).depends_on(sink, gpu);

    const auto      graph = built(builder);
    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/2});
    xgraph_session  session(graph, executor);
    auto future = std::async(std::launch::async, [&] { return session.evaluate({sink}); });

    done->complete();
    ASSERT_TRUE(future.get().ok());
    EXPECT_EQ(std::any_cast<int>(*session.result(sink)), 41);
}

TEST(XGraphAsync, succeeded_event_waits_for_completion)
{
    auto done = std::make_shared<fake_completion>();

    std::mutex                     mu;
    std::condition_variable        cv;
    std::vector<xgraph_node_state> states;
    bool                           launched = false;

    xgraph_builder builder;
    const node_id  gpu = builder.add_async_node("gpu",
        [&](const node_inputs&) -> async_result
        {
            {
                const std::lock_guard<std::mutex> lock(mu);
                launched = true;
            }
            cv.notify_all();
            return {1, done};
        });

    const auto              graph = built(builder);
    xgraph_executor_options options;
    options.number_of_threads = 2;
    options.on_node_event     = [&](const xgraph_node_event& event)
    {
        const std::lock_guard<std::mutex> lock(mu);
        states.push_back(event.state_);
        cv.notify_all();
    };
    xgraph_executor executor(options);
    xgraph_session  session(graph, executor);
    auto future = std::async(std::launch::async, [&] { return session.evaluate({gpu}); });

    {
        std::unique_lock<std::mutex> lock(mu);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return launched; }));
        ASSERT_EQ(states.size(), 1U);
        EXPECT_EQ(states[0], xgraph_node_state::started);
    }

    done->complete();
    ASSERT_TRUE(future.get().ok());
    const std::lock_guard<std::mutex> lock(mu);
    ASSERT_EQ(states.size(), 2U);
    EXPECT_EQ(states[1], xgraph_node_state::succeeded);
}

TEST(XGraphAsync, default_wait_completion_still_unblocks)
{
    class wait_only : public device_completion
    {
    public:
        bool ready() const override { return ready_.load(std::memory_order_acquire); }

        void wait() override
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return ready(); });
        }

        void complete()
        {
            ready_.store(true, std::memory_order_release);
            cv_.notify_all();
        }

    private:
        std::mutex              mutex_;
        std::condition_variable cv_;
        std::atomic<bool>       ready_{false};
    };

    auto done = std::make_shared<wait_only>();

    xgraph_builder builder;
    const node_id  gpu = builder.add_async_node(
        "gpu", [done](const node_inputs&) -> async_result { return {9, done}; });

    const auto      graph = built(builder);
    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/2});
    xgraph_session  session(graph, executor);
    auto future = std::async(std::launch::async, [&] { return session.evaluate({gpu}); });

    done->complete();
    ASSERT_TRUE(future.get().ok());
    EXPECT_EQ(std::any_cast<int>(*session.result(gpu)), 9);
}
