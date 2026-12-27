// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include <any>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "XGraphTest.h"
#include "xgraph_builder.h"
#include "xgraph_call.h"
#include "xgraph_completion.h"
#include "xgraph_discovery.h"
#include "xgraph_executor.h"
#include "xgraph_session.h"

using namespace xgraph;

namespace
{

std::shared_ptr<const xgraph_dependency_graph> built(const xgraph_builder& builder)
{
    std::shared_ptr<xgraph_dependency_graph> g;
    EXPECT_TRUE(builder.build(g).ok());
    return g;
}

int sum_of(const node_inputs& inputs)
{
    int sum = 1;
    for (std::size_t i = 0; i < inputs.size(); ++i)
    {
        sum += inputs.get<int>(i);
    }
    return sum;
}

/// A source, `width` nodes that read it and a node that reads them all.
struct fan
{
    explicit fan(const int width)
    {
        xgraph_builder builder;
        source_ = builder.add_input("source");
        sink_ =
            builder.add_node("sink", [](const node_inputs& in) -> std::any { return sum_of(in); });
        for (int i = 0; i < width; ++i)
        {
            const node_id middle = builder.add_node(
                "middle", [](const node_inputs& in) -> std::any { return sum_of(in); });
            builder.depends_on(middle, source_).depends_on(sink_, middle);
        }
        graph_ = built(builder);
    }

    static int expected(const int width, const int source) { return 1 + width * (source + 1); }

    std::shared_ptr<const xgraph_dependency_graph> graph_;
    node_id                                        source_ = 0;
    node_id                                        sink_   = 0;
};

void expect_value(const xgraph_session& session, const node_id id, const int expected)
{
    const std::any* value = session.result(id);
    ASSERT_NE(value, nullptr);
    EXPECT_EQ(std::any_cast<int>(*value), expected);
}

struct counted
{
    static std::atomic<int> copies;
    counted() = default;
    counted(const counted&) { ++copies; }
    counted(counted&&) noexcept = default;
    int value_                  = 7;
};
std::atomic<int> counted::copies{0};

struct only_movable
{
    std::unique_ptr<int> value_;
};

only_movable make_only_movable()
{
    return {std::make_unique<int>(5)};
}

int read_only_movable(const only_movable& m, const int& add)
{
    return *m.value_ + add;
}

}  // namespace

// --- One ready queue per executor ------------------------------------------

TEST(XGraphScheduler, one_thread_runs_everything_on_the_caller)
{
    xgraph_builder               builder;
    std::vector<std::thread::id> seen;
    const node_id                a = builder.add_node("a",
        [&](const node_inputs&) -> std::any
        {
            seen.push_back(std::this_thread::get_id());
            return 1;
        });
    const node_id                b = builder.add_node("b",
        [&](const node_inputs&) -> std::any
        {
            seen.push_back(std::this_thread::get_id());
            return 2;
        });
    xgraph_executor_options      options;
    options.number_of_threads = 1;
    xgraph_executor executor(options);
    xgraph_session  session(built(builder), executor);
    ASSERT_TRUE(session.evaluate({a, b}).ok());
    ASSERT_EQ(seen.size(), 2U);
    EXPECT_EQ(seen[0], std::this_thread::get_id());
    EXPECT_EQ(seen[1], std::this_thread::get_id());
}

TEST(XGraphScheduler, runs_from_several_threads_share_one_executor)
{
    const fan       graph(40);
    xgraph_executor executor;

    std::vector<std::thread> callers;
    std::atomic<int>         wrong{0};
    callers.reserve(8);
    for (int t = 0; t < 8; ++t)
    {
        callers.emplace_back(
            [&, t]
            {
                for (int round = 0; round < 50; ++round)
                {
                    xgraph_session session(graph.graph_, executor);
                    session.set_input(graph.source_, t + round);
                    const bool ok = session.evaluate({graph.sink_}).ok();
                    if (!ok || std::any_cast<int>(*session.result(graph.sink_)) !=
                                   fan::expected(40, t + round))
                    {
                        ++wrong;
                    }
                }
            });
    }
    for (auto& caller : callers)
    {
        caller.join();
    }
    EXPECT_EQ(wrong.load(), 0);
}

TEST(XGraphScheduler, a_node_can_start_a_run_on_its_own_executor)
{
    for (const int threads : {1, 2, 4})
    {
        xgraph_executor_options options;
        options.number_of_threads = threads;
        xgraph_executor executor(options);
        const fan       inner(5);

        xgraph_builder builder;
        const node_id  sink =
            builder.add_node("sink", [](const node_inputs& in) -> std::any { return sum_of(in); });
        for (int i = 0; i < 2 * threads; ++i)
        {
            const node_id nested = builder.add_node("nested",
                [&](const node_inputs&) -> std::any
                {
                    xgraph_session session(inner.graph_, executor);
                    session.set_input(inner.source_, 1);
                    if (!session.evaluate({inner.sink_}).ok())
                    {
                        throw std::runtime_error("inner run failed");
                    }
                    return std::any_cast<int>(*session.result(inner.sink_));
                });
            builder.depends_on(sink, nested);
        }
        xgraph_session session(built(builder), executor);
        ASSERT_TRUE(session.evaluate({sink}).ok());
        expect_value(session, sink, 1 + 2 * threads * fan::expected(5, 1));
    }
}

TEST(XGraphScheduler, a_run_finishes_whatever_submit_does)
{
    const fan graph(20);

    std::vector<std::function<void()>>                      later;
    std::mutex                                              later_mutex;
    std::vector<std::function<void(std::function<void()>)>> submits{
        [](const std::function<void()>& f) { f(); },
        [](const std::function<void()>&) {},
        [](const std::function<void()>&) { throw std::runtime_error("refused"); },
        [&](std::function<void()> f)
        {
            const std::lock_guard<std::mutex> lock(later_mutex);
            later.push_back(std::move(f));
        }};
    for (const auto& submit : submits)
    {
        xgraph_executor_options options;
        options.number_of_threads = 4;
        options.submit            = submit;
        xgraph_executor executor(options);
        xgraph_session  session(graph.graph_, executor);
        session.set_input(graph.source_, 2);
        ASSERT_TRUE(session.evaluate({graph.sink_}).ok());
        expect_value(session, graph.sink_, fan::expected(20, 2));
    }
    // A callable may run after its executor is gone.
    for (const auto& f : later)
    {
        f();
    }
}

TEST(XGraphScheduler, work_is_shared_with_threads_from_submit)
{
    std::vector<std::thread> borrowed;
    std::mutex               borrowed_mutex;
    std::atomic<int>         arrived{0};

    // Each node waits for the other, so two threads must take part.
    xgraph_builder builder;
    const auto     meet = [&](const node_inputs&) -> std::any
    {
        ++arrived;
        while (arrived.load() < 2)
        {
            std::this_thread::yield();
        }
        return 0;
    };
    const node_id a = builder.add_node("a", meet);
    const node_id b = builder.add_node("b", meet);
    {
        xgraph_executor_options options;
        options.number_of_threads = 2;
        options.submit            = [&](std::function<void()> f)
        {
            const std::lock_guard<std::mutex> lock(borrowed_mutex);
            borrowed.emplace_back(std::move(f));
        };
        xgraph_executor executor(options);
        xgraph_session  session(built(builder), executor);
        ASSERT_TRUE(session.evaluate({a, b}).ok());
    }
    EXPECT_EQ(borrowed.size(), 1U);
    for (auto& thread : borrowed)
    {
        thread.join();
    }
}

// --- Inputs by reference ---------------------------------------------------

TEST(XGraphInputs, work_reads_results_without_copying_them)
{
    xgraph_builder builder;
    const node_id  source = builder.add_node(
        "source", [](const node_inputs&) -> std::any { return std::any(counted{}); });
    const node_id sink = builder.add_node(
        "sink", call([](const counted& a, const counted& b) { return a.value_ + b.value_; }));
    builder.depends_on(sink, source).depends_on(sink, source);

    xgraph_executor executor;
    xgraph_session  session(built(builder), executor);
    counted::copies = 0;
    ASSERT_TRUE(session.evaluate({sink}).ok());
    expect_value(session, sink, 14);
    EXPECT_EQ(counted::copies.load(), 0);
}

TEST(XGraphInputs, a_result_that_cannot_be_copied_is_shared)
{
    xgraph_builder builder;
    const node_id  source = builder.add_node("source", call(&make_only_movable));
    const node_id  add    = builder.add_input("add");
    const node_id  sink   = builder.add_node("sink", call(&read_only_movable));
    builder.depends_on(sink, source).depends_on(sink, add);

    xgraph_executor executor;
    xgraph_session  base(built(builder), executor);
    base.set_input(add, 1);
    ASSERT_TRUE(base.evaluate({sink}).ok());
    xgraph_session other = base;
    other.set_input(add, 2);
    ASSERT_TRUE(other.evaluate({sink}).ok());
    expect_value(base, sink, 6);
    expect_value(other, sink, 7);
    EXPECT_EQ(base.result(source), other.result(source));
}

TEST(XGraphInputs, a_type_error_names_the_node_and_the_input)
{
    xgraph_builder builder;
    const node_id  quote = builder.add_input("quote");
    const node_id  curve = builder.add_node("curve", call([](int x) { return x; }));
    builder.depends_on(curve, quote);

    xgraph_executor executor;
    xgraph_session  session(built(builder), executor);
    session.set_input(quote, 0.5);
    const auto status = session.evaluate({curve});
    EXPECT_EQ(
        status.message(), "node \"curve\" reads input 0 (\"quote\") as int, but it holds double");
}

TEST(XGraphInputs, call_checks_the_number_of_inputs)
{
    xgraph_builder  builder;
    const node_id   lonely = builder.add_node("lonely", call([](int x) { return x; }));
    xgraph_executor executor;
    xgraph_session  session(built(builder), executor);
    EXPECT_EQ(session.evaluate({lonely}).message(), "node \"lonely\" takes 1 inputs, but has 0");
}

// --- Discovery as data -----------------------------------------------------

namespace
{

/// Key n needs key n - 1; key 0 is an input.
std::optional<recipe<int>> chain(const int key)
{
    if (key == 0)
    {
        return recipe<int>{"0", {}, {}};
    }
    return recipe<int>{std::to_string(key),
        {key - 1},
        [](const node_inputs& in) -> std::any { return in.get<int>(0) + 1; }};
}

}  // namespace

/// The node of a key, or an id outside every graph if it has none.
template <class Found, class Key> node_id node_of(const Found& found, const Key& key)
{
    return found.find(key).value_or(static_cast<node_id>(-1));
}

TEST(XGraphDiscovery, a_deep_chain_is_discovered_and_evaluated)
{
    constexpr int length = 100000;
    const auto    found  = discover<int>({length}, chain);
    ASSERT_TRUE(found.ok());
    xgraph_executor executor;
    xgraph_session  session(found.graph_, executor);
    session.set_input(node_of(found, 0), 0);
    ASSERT_TRUE(session.evaluate({node_of(found, length)}).ok());
    expect_value(session, node_of(found, length), length);
}

TEST(XGraphDiscovery, the_rule_is_called_once_per_key_and_order_is_kept)
{
    std::unordered_map<std::string, int> calls;
    const auto rule = [&](const std::string& key) -> std::optional<recipe<std::string>>
    {
        ++calls[key];
        if (key == "top")
        {
            return recipe<std::string>{key,
                {"b", "a", "b"},
                [](const node_inputs& in) -> std::any
                {
                    return in.get<std::string>(0) + in.get<std::string>(1) + in.get<std::string>(2);
                }};
        }
        return recipe<std::string>{
            key, {}, [key = key](const node_inputs&) -> std::any { return key; }};
    };
    const auto found = discover<std::string>({"top", "a"}, rule);
    ASSERT_TRUE(found.ok());
    for (const auto& [key, count] : calls)
    {
        EXPECT_EQ(count, 1) << key;
    }
    xgraph_executor executor;
    xgraph_session  session(found.graph_, executor);
    ASSERT_TRUE(session.evaluate({node_of(found, "top")}).ok());
    EXPECT_EQ(std::any_cast<std::string>(*session.result(node_of(found, "top"))), "bab");
}

TEST(XGraphDiscovery, every_missing_key_is_reported_with_its_path)
{
    const auto rule = [](const int key) -> std::optional<recipe<int>>
    {
        const auto work = [](const node_inputs&) -> std::any { return 0; };
        if (key == 1)
        {
            return recipe<int>{"1", {2, 3}, work};
        }
        if (key == 2)
        {
            return recipe<int>{"2", {4}, work};
        }
        return std::nullopt;
    };
    const auto found = discover<int>({1}, rule);
    EXPECT_FALSE(found.ok());
    ASSERT_EQ(found.missing_.size(), 2U);
    EXPECT_EQ(found.missing_[0].path_, (std::vector<int>{1, 3}));
    EXPECT_EQ(found.missing_[1].path_, (std::vector<int>{1, 2, 4}));
}

TEST(XGraphDiscovery, a_cycle_is_reported_by_its_keys)
{
    const auto rule = [](const int key) -> std::optional<recipe<int>>
    {
        return recipe<int>{std::to_string(key),
            {key == 3 ? 1 : key + 1},
            [](const node_inputs&) -> std::any { return 0; }};
    };
    const auto found = discover<int>({0}, rule);
    EXPECT_FALSE(found.ok());
    EXPECT_EQ(found.cycle_, (std::vector<int>{1, 2, 3}));
}

TEST(XGraphDiscovery, needs_without_work_are_rejected)
{
    const auto rule = [](const int key) -> std::optional<recipe<int>>
    {
        return recipe<int>{
            std::to_string(key), key == 0 ? std::vector<int>{1} : std::vector<int>{}, {}};
    };
    const auto found = discover<int>({0}, rule);
    EXPECT_FALSE(found.ok());
    EXPECT_EQ(found.status_.code(), xgraph_build_status_code::missing_work);
}

TEST(XGraphDiscovery, async_recipe_runs_through_completion)
{
    class ready_now : public device_completion
    {
    public:
        bool ready() const override { return true; }
        void wait() override {}
    };

    const auto rule = [](const int key) -> std::optional<recipe<int>>
    {
        if (key == 0)
        {
            return recipe<int>{"0", {}, {}};
        }
        recipe<int> made;
        made.name_       = "1";
        made.needs_      = {0};
        made.async_work_ = [](const node_inputs& in) -> async_result
        { return {in.get<int>(0) + 1, std::make_shared<ready_now>()}; };
        return made;
    };
    const auto found = discover<int>({1}, rule);
    ASSERT_TRUE(found.ok());
    xgraph_executor executor(xgraph_executor_options{1});
    xgraph_session  session(found.graph_, executor);
    session.set_input(node_of(found, 0), 4);
    ASSERT_TRUE(session.evaluate({node_of(found, 1)}).ok());
    EXPECT_EQ(std::any_cast<int>(*session.result(node_of(found, 1))), 5);
}

TEST(XGraphDiscovery, recipe_with_work_and_async_work_is_rejected)
{
    const auto rule = [](const int) -> std::optional<recipe<int>>
    {
        recipe<int> made;
        made.name_       = "both";
        made.work_       = [](const node_inputs&) -> std::any { return 1; };
        made.async_work_ = [](const node_inputs&) -> async_result { return {1, nullptr}; };
        return made;
    };
    const auto found = discover<int>({0}, rule);
    EXPECT_FALSE(found.ok());
    EXPECT_EQ(found.status_.code(), xgraph_build_status_code::missing_work);
    EXPECT_NE(found.status_.message().find("both work and async work"), std::string::npos)
        << found.status_.message();
}

TEST(XGraphDiscovery, what_a_rule_throws_reaches_the_caller)
{
    const auto rule = [](const int) -> std::optional<recipe<int>>
    { throw std::runtime_error("no rules"); };
    EXPECT_THROW(static_cast<void>(discover<int>({0}, rule)), std::runtime_error);
}

// --- Outcomes, events and evaluate() options -------------------------------

TEST(XGraphReport, every_node_without_a_result_is_listed)
{
    xgraph_builder builder;
    const auto     boom = [](const node_inputs&) -> std::any { throw std::runtime_error("boom"); };
    const node_id  a    = builder.add_node("a", boom);
    const node_id  b    = builder.add_node("b", boom);
    const node_id  c    = builder.add_node("c", [](const node_inputs&) -> std::any { return 0; });
    builder.depends_on(c, b);

    xgraph_executor executor;
    xgraph_session  session(built(builder), executor);
    const auto      status = session.evaluate({a, c});
    EXPECT_EQ(status.failed_node(), a);
    ASSERT_EQ(status.outcomes().size(), 3U);
    EXPECT_EQ(status.outcomes()[1].node_, b);
    EXPECT_EQ(status.outcomes()[2].state_, xgraph_node_state::skipped);
    EXPECT_THROW(std::rethrow_exception(status.outcomes()[1].error_), std::runtime_error);
}

TEST(XGraphReport, events_tell_runs_and_outcomes_apart)
{
    xgraph_builder builder;
    const node_id  a = builder.add_node(
        "a", [](const node_inputs&) -> std::any { throw std::runtime_error("boom"); });
    const node_id b = builder.add_node("b", [](const node_inputs&) -> std::any { return 0; });
    builder.depends_on(b, a);

    std::vector<std::pair<std::uint64_t, xgraph_node_state>> events;
    xgraph_executor_options                                  options;
    options.on_node_event = [&](const xgraph_node_event& e)
    { events.emplace_back(e.run_id_, e.state_); };
    xgraph_executor executor(options);
    xgraph_session  session(built(builder), executor);

    xgraph_evaluate_options evaluate;
    evaluate.run_id = 42;
    EXPECT_FALSE(session.evaluate({b}, evaluate).ok());
    const std::vector<std::pair<std::uint64_t, xgraph_node_state>> expected{
        {42, xgraph_node_state::started},
        {42, xgraph_node_state::failed},
        {42, xgraph_node_state::skipped}};
    EXPECT_EQ(events, expected);
}

TEST(XGraphReport, cancelling_keeps_what_finished)
{
    xgraph_cancel_token stop;
    xgraph_builder      builder;
    const node_id       a = builder.add_node("a",
        [&](const node_inputs&) -> std::any
        {
            stop.cancel();
            return 1;
        });
    const node_id       b = builder.add_node("b", call([](int x) { return x + 1; }));
    builder.depends_on(b, a);

    xgraph_executor         executor;
    xgraph_session          session(built(builder), executor);
    xgraph_evaluate_options options;
    options.stop      = stop;
    const auto status = session.evaluate({b}, options);
    EXPECT_EQ(status.code(), xgraph_execution_status_code::cancelled);
    ASSERT_EQ(status.outcomes().size(), 1U);
    EXPECT_EQ(status.outcomes()[0].state_, xgraph_node_state::cancelled);
    EXPECT_NE(session.result(a), nullptr);
    EXPECT_EQ(session.result(b), nullptr);

    ASSERT_TRUE(session.evaluate({b}).ok());
    expect_value(session, b, 2);
}

TEST(XGraphReport, keeping_only_targets_still_invalidates_what_is_downstream)
{
    const auto found = discover<int>({3}, chain);
    ASSERT_TRUE(found.ok());
    xgraph_executor executor;
    xgraph_session  session(found.graph_, executor);
    session.set_input(node_of(found, 0), 0);

    xgraph_evaluate_options options;
    options.keep_only_targets = true;
    ASSERT_TRUE(session.evaluate({node_of(found, 3)}, options).ok());
    expect_value(session, node_of(found, 3), 3);
    EXPECT_EQ(session.result(node_of(found, 1)), nullptr);
    EXPECT_EQ(session.result(node_of(found, 2)), nullptr);

    session.set_input(node_of(found, 0), 10);
    EXPECT_EQ(session.result(node_of(found, 3)), nullptr);
    ASSERT_TRUE(session.evaluate({node_of(found, 3)}).ok());
    expect_value(session, node_of(found, 3), 13);
}
