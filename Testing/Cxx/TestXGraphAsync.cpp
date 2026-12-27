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
#include <thread>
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
        registered_ = true;
        cv_.notify_all();
    }

    void wait_until_registered()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return registered_ || ready_ || failed_; });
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
    bool                               ready_      = false;
    bool                               failed_     = false;
    bool                               registered_ = false;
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

TEST(XGraphAsync, delayed_failure_after_registration_skips_dependents)
{
    auto             done = std::make_shared<fake_completion>();
    std::atomic<int> ran{0};

    xgraph_builder builder;
    const node_id  gpu = builder.add_async_node(
        "gpu", [done](const node_inputs&) -> async_result { return {1, done}; });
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

    done->wait_until_registered();
    done->fail("device failed");
    const xgraph_execution_status status = future.get();
    ASSERT_FALSE(status.ok());
    EXPECT_EQ(status.code(), xgraph_execution_status_code::node_failed);
    EXPECT_EQ(status.failed_node(), gpu);
    EXPECT_EQ(ran.load(), 1);
    EXPECT_EQ(session.result(gpu), nullptr);
    EXPECT_EQ(session.result(next), nullptr);
    EXPECT_EQ(std::any_cast<int>(*session.result(other)), 3);
}

TEST(XGraphAsync, delayed_default_wait_failure_is_reported)
{
    class delayed_fail : public device_completion
    {
    public:
        bool ready() const override { return done_.load(std::memory_order_acquire); }

        void wait() override
        {
            entered_.store(true, std::memory_order_release);
            cv_started_.notify_all();
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return ready(); });
            throw std::runtime_error("default wait failed");
        }

        void wait_until_waiting()
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_started_.wait(lock, [this] { return entered_.load(); });
        }

        void complete()
        {
            done_.store(true, std::memory_order_release);
            cv_.notify_all();
        }

    private:
        std::mutex              mutex_;
        std::condition_variable cv_;
        std::condition_variable cv_started_;
        std::atomic<bool>       done_{false};
        std::atomic<bool>       entered_{false};
    };

    auto           done = std::make_shared<delayed_fail>();
    xgraph_builder builder;
    const node_id  gpu = builder.add_async_node(
        "gpu", [done](const node_inputs&) -> async_result { return {9, done}; });
    const auto      graph = built(builder);
    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/2});
    xgraph_session  session(graph, executor);
    auto future = std::async(std::launch::async, [&] { return session.evaluate({gpu}); });

    done->wait_until_waiting();
    done->complete();
    const xgraph_execution_status status = future.get();
    ASSERT_FALSE(status.ok());
    EXPECT_EQ(session.result(gpu), nullptr);
}

TEST(XGraphAsync, observer_on_async_success_does_not_hold_scheduler_lock)
{
    auto                    done = std::make_shared<fake_completion>();
    std::mutex              mu;
    std::condition_variable cv;
    bool                    entered = false;
    bool                    release = false;

    xgraph_builder builder;
    const node_id  gpu = builder.add_async_node(
        "gpu", [done](const node_inputs&) -> async_result { return {1, done}; });
    const node_id cpu   = builder.add_node("cpu", [](const node_inputs&) -> std::any { return 2; });
    const auto    graph = built(builder);

    xgraph_executor_options options;
    options.number_of_threads = 2;
    options.on_node_event     = [&](const xgraph_node_event& event)
    {
        if (event.state_ == xgraph_node_state::succeeded && event.node_ == gpu)
        {
            std::unique_lock<std::mutex> lock(mu);
            entered = true;
            cv.notify_all();
            cv.wait(lock, [&] { return release; });
        }
    };
    xgraph_executor executor(options);
    xgraph_session  first(graph, executor);
    xgraph_session  second(graph, executor);

    auto blocked = std::async(std::launch::async, [&] { return first.evaluate({gpu}); });
    done->wait_until_registered();
    auto completer = std::async(std::launch::async, [&] { done->complete(); });
    {
        std::unique_lock<std::mutex> lock(mu);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(2), [&] { return entered; }));
    }

    auto other = std::async(std::launch::async, [&] { return second.evaluate({cpu}); });
    ASSERT_EQ(other.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(other.get().ok());

    {
        const std::lock_guard<std::mutex> lock(mu);
        release = true;
    }
    cv.notify_all();
    completer.get();
    EXPECT_TRUE(blocked.get().ok());
}

TEST(XGraphAsync, immediate_callback_with_keep_only_targets)
{
    class instant : public device_completion
    {
    public:
        bool ready() const override { return false; }
        void wait() override {}
        void on_complete(std::function<void()> cb) override { cb(); }
    };

    auto           done = std::make_shared<instant>();
    xgraph_builder builder;
    const node_id  src  = builder.add_input("src");
    const node_id  gpu  = builder.add_async_node("gpu",
        [done](const node_inputs& in) -> async_result { return {in.get<int>(0) + 1, done}; });
    const node_id  sink = builder.add_node(
        "sink", [](const node_inputs& in) -> std::any { return in.get<int>(0) + 1; });
    builder.depends_on(gpu, src).depends_on(sink, gpu);

    const auto              graph = built(builder);
    xgraph_executor_options options;
    options.number_of_threads = 4;
    options.submit = [](std::function<void()> task) { std::thread(std::move(task)).detach(); };
    xgraph_executor executor(options);
    xgraph_session  session(graph, executor);
    ASSERT_TRUE(session.set_input(src, 1));
    xgraph_evaluate_options eval;
    eval.keep_only_targets = true;
    ASSERT_TRUE(session.evaluate({sink}, eval).ok());
    EXPECT_EQ(std::any_cast<int>(*session.result(sink)), 3);
}

TEST(XGraphAsync, inflight_limit_still_computes_every_async_node)
{
    auto first  = std::make_shared<fake_completion>();
    auto second = std::make_shared<fake_completion>();

    xgraph_builder builder;
    const node_id  a = builder.add_async_node(
        "a", [first](const node_inputs&) -> async_result { return {1, first}; });
    const node_id b = builder.add_async_node(
        "b", [second](const node_inputs&) -> async_result { return {2, second}; });

    const auto              graph = built(builder);
    xgraph_executor_options options;
    options.number_of_threads  = 2;
    options.max_inflight_async = 1;
    xgraph_executor executor(options);
    xgraph_session  session(graph, executor);
    auto future = std::async(std::launch::async, [&] { return session.evaluate({a, b}); });

    first->complete();
    second->complete();
    ASSERT_TRUE(future.get().ok());
    EXPECT_EQ(std::any_cast<int>(*session.result(a)), 1);
    EXPECT_EQ(std::any_cast<int>(*session.result(b)), 2);
}

TEST(XGraphAsync, inflight_limit_caps_concurrent_launches)
{
    constexpr int                                 count = 8;
    std::vector<std::shared_ptr<fake_completion>> dones;
    std::vector<node_id>                          ids;
    dones.reserve(count);
    for (int i = 0; i < count; ++i)
    {
        dones.push_back(std::make_shared<fake_completion>());
    }

    std::atomic<int> launched{0};
    std::mutex       launched_mutex;
    std::vector<int> launched_ids;

    xgraph_builder builder;
    ids.reserve(count);
    for (int i = 0; i < count; ++i)
    {
        ids.push_back(builder.add_async_node("async" + std::to_string(i),
            [&, i](const node_inputs&) -> async_result
            {
                {
                    const std::lock_guard<std::mutex> lock(launched_mutex);
                    launched_ids.push_back(i);
                }
                launched.fetch_add(1, std::memory_order_acq_rel);
                return {i, dones[static_cast<std::size_t>(i)]};
            }));
    }

    const auto              graph = built(builder);
    xgraph_executor_options options;
    options.number_of_threads  = 4;
    options.max_inflight_async = 1;
    xgraph_executor executor(options);
    xgraph_session  session(graph, executor);
    auto            future = std::async(std::launch::async, [&] { return session.evaluate(ids); });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (int expected = 1; expected <= count; ++expected)
    {
        while (launched.load(std::memory_order_acquire) < expected &&
               std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ASSERT_GE(launched.load(), expected);
        // Give other workers time to overshoot if the slot was not reserved.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        EXPECT_EQ(launched.load(), expected);

        int launched_id = -1;
        {
            const std::lock_guard<std::mutex> lock(launched_mutex);
            ASSERT_FALSE(launched_ids.empty());
            launched_id = launched_ids.front();
            launched_ids.erase(launched_ids.begin());
        }
        dones[static_cast<std::size_t>(launched_id)]->complete();
    }
    ASSERT_TRUE(future.get().ok());
    EXPECT_EQ(launched.load(), count);
    for (int i = 0; i < count; ++i)
    {
        EXPECT_EQ(std::any_cast<int>(*session.result(ids[static_cast<std::size_t>(i)])), i);
    }
}

TEST(XGraphAsync, throwing_async_launch_releases_the_inflight_slot)
{
    auto           done = std::make_shared<fake_completion>();
    xgraph_builder builder;
    const node_id  bad  = builder.add_async_node("bad",
        [](const node_inputs&) -> async_result { throw std::runtime_error("launch failed"); });
    const node_id  good = builder.add_async_node(
        "good", [done](const node_inputs&) -> async_result { return {7, done}; });

    const auto              graph = built(builder);
    xgraph_executor_options options;
    options.number_of_threads  = 2;
    options.max_inflight_async = 1;
    xgraph_executor executor(options);
    xgraph_session  session(graph, executor);
    auto future = std::async(std::launch::async, [&] { return session.evaluate({bad, good}); });

    done->complete();
    const xgraph_execution_status status = future.get();
    ASSERT_FALSE(status.ok());
    EXPECT_EQ(status.failed_node(), bad);
    EXPECT_EQ(std::any_cast<int>(*session.result(good)), 7);
}

TEST(XGraphAsync, immediate_async_completion_releases_the_inflight_slot)
{
    xgraph_builder builder;
    const node_id  first = builder.add_async_node(
        "first", [](const node_inputs&) -> async_result { return {1, nullptr}; });
    const node_id second = builder.add_async_node(
        "second", [](const node_inputs&) -> async_result { return {2, nullptr}; });

    const auto              graph = built(builder);
    xgraph_executor_options options;
    options.number_of_threads  = 2;
    options.max_inflight_async = 1;
    xgraph_executor executor(options);
    xgraph_session  session(graph, executor);
    ASSERT_TRUE(session.evaluate({first, second}).ok());
    EXPECT_EQ(std::any_cast<int>(*session.result(first)), 1);
    EXPECT_EQ(std::any_cast<int>(*session.result(second)), 2);
}

TEST(XGraphAsync, late_completion_callback_after_evaluate_is_safe)
{
    class stored_callback : public device_completion
    {
    public:
        bool ready() const override { return ready_.load(std::memory_order_acquire); }

        void wait() override
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return ready(); });
        }

        void on_complete(std::function<void()> cb) override
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            callback_   = std::move(cb);
            registered_ = true;
            cv_.notify_all();
        }

        void wait_until_registered()
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return registered_; });
        }

        void complete()
        {
            ready_.store(true, std::memory_order_release);
            cv_.notify_all();
        }

        void invoke_stored()
        {
            std::function<void()> cb;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                cb = callback_;
            }
            if (cb)
            {
                cb();
            }
        }

    private:
        mutable std::mutex      mutex_;
        std::condition_variable cv_;
        std::function<void()>   callback_;
        std::atomic<bool>       ready_{false};
        bool                    registered_ = false;
    };

    auto           done = std::make_shared<stored_callback>();
    xgraph_builder builder;
    const node_id  gpu = builder.add_async_node(
        "gpu", [done](const node_inputs&) -> async_result { return {3, done}; });

    const auto      graph = built(builder);
    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/2});
    xgraph_session  session(graph, executor);
    auto future = std::async(std::launch::async, [&] { return session.evaluate({gpu}); });

    done->wait_until_registered();
    done->complete();
    done->invoke_stored();
    ASSERT_TRUE(future.get().ok());
    EXPECT_EQ(std::any_cast<int>(*session.result(gpu)), 3);

    done->invoke_stored();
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
