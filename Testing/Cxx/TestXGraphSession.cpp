// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include <algorithm>
#include <any>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "XGraphTest.h"
#include "xgraph_builder.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_executor.h"
#include "xgraph_session.h"
#include "xgraph_types.h"

using namespace xgraph;

namespace
{

double value_of(const xgraph_session& session, node_id id)
{
    const std::any* result = session.result(id);
    return result == nullptr ? -1.0 : std::any_cast<double>(*result);
}

/// Two quotes, a curve on each, and a price on both curves. Counts how often
/// each computed node runs.
struct two_curve_market
{
    std::shared_ptr<xgraph_dependency_graph> graph_;
    node_id                                  discount_quote_ = 0;
    node_id                                  forecast_quote_ = 0;
    node_id                                  discount_       = 0;
    node_id                                  forecast_       = 0;
    node_id                                  price_          = 0;
    std::atomic<int>                         discount_runs_{0};
    std::atomic<int>                         forecast_runs_{0};
    std::atomic<int>                         price_runs_{0};

    two_curve_market()
    {
        xgraph_builder builder;
        discount_quote_ = builder.add_input("discount quote");
        forecast_quote_ = builder.add_input("forecast quote");
        discount_       = builder.add_node("discount",
            [this](const std::vector<std::any>& inputs) -> std::any
            {
                ++discount_runs_;
                return std::any_cast<double>(inputs[0]) * 10.0;
            });
        forecast_       = builder.add_node("forecast",
            [this](const std::vector<std::any>& inputs) -> std::any
            {
                ++forecast_runs_;
                return std::any_cast<double>(inputs[0]) * 100.0;
            });
        price_          = builder.add_node("price",
            [this](const std::vector<std::any>& inputs) -> std::any
            {
                ++price_runs_;
                return std::any_cast<double>(inputs[0]) + std::any_cast<double>(inputs[1]);
            });
        builder.depends_on(discount_, discount_quote_)
            .depends_on(forecast_, forecast_quote_)
            .depends_on(price_, discount_)
            .depends_on(price_, forecast_);
        EXPECT_TRUE(builder.build(graph_).ok());
    }
};

}  // namespace

TEST(XGraphSession, new_quote_recomputes_only_what_depends_on_it)
{
    two_curve_market market;
    xgraph_executor  executor;
    xgraph_session   session(market.graph_, executor);
    ASSERT_TRUE(session.set_input(market.discount_quote_, 1.0));
    ASSERT_TRUE(session.set_input(market.forecast_quote_, 2.0));
    ASSERT_TRUE(session.evaluate({market.price_}).ok());
    EXPECT_DOUBLE_EQ(value_of(session, market.price_), 210.0);

    ASSERT_TRUE(session.set_input(market.forecast_quote_, 3.0));
    EXPECT_EQ(session.result(market.forecast_), nullptr);
    EXPECT_EQ(session.result(market.price_), nullptr);
    EXPECT_DOUBLE_EQ(value_of(session, market.discount_), 10.0);

    ASSERT_TRUE(session.evaluate({market.price_}).ok());
    EXPECT_DOUBLE_EQ(value_of(session, market.price_), 310.0);
    EXPECT_EQ(market.discount_runs_.load(), 1);
    EXPECT_EQ(market.forecast_runs_.load(), 2);
    EXPECT_EQ(market.price_runs_.load(), 2);

    // Nothing changed, so nothing runs.
    ASSERT_TRUE(session.evaluate({market.price_, market.discount_}).ok());
    EXPECT_EQ(market.price_runs_.load(), 2);
}

TEST(XGraphSession, evaluates_only_what_the_targets_need)
{
    two_curve_market market;
    xgraph_executor  executor;
    xgraph_session   session(market.graph_, executor);
    ASSERT_TRUE(session.set_input(market.discount_quote_, 1.0));

    // The forecast quote has no value, and the discount curve needs none.
    ASSERT_TRUE(session.evaluate({market.discount_}).ok());
    EXPECT_DOUBLE_EQ(value_of(session, market.discount_), 10.0);
    EXPECT_EQ(market.forecast_runs_.load(), 0);
    EXPECT_EQ(market.price_runs_.load(), 0);
    EXPECT_TRUE(session.evaluate({}).ok());
}

// A copy is a scenario: it shares what it did not change, by address, and
// neither session sees the other's inputs.
TEST(XGraphSession, copy_shares_results_and_is_independent)
{
    two_curve_market market;
    xgraph_executor  executor;
    xgraph_session   base(market.graph_, executor);
    ASSERT_TRUE(base.set_input(market.discount_quote_, 1.0));
    ASSERT_TRUE(base.set_input(market.forecast_quote_, 2.0));
    ASSERT_TRUE(base.evaluate({market.price_}).ok());

    xgraph_session bumped = base;
    ASSERT_TRUE(bumped.set_input(market.forecast_quote_, 3.0));
    ASSERT_TRUE(bumped.evaluate({market.price_}).ok());
    EXPECT_DOUBLE_EQ(value_of(base, market.price_), 210.0);
    EXPECT_DOUBLE_EQ(value_of(bumped, market.price_), 310.0);
    EXPECT_EQ(bumped.result(market.discount_), base.result(market.discount_));
    EXPECT_EQ(market.discount_runs_.load(), 1);
}

TEST(XGraphSession, input_without_a_value_is_reported_and_can_be_supplied)
{
    two_curve_market market;
    xgraph_executor  executor;
    xgraph_session   session(market.graph_, executor);
    ASSERT_TRUE(session.set_input(market.discount_quote_, 1.0));

    const xgraph_execution_status status = session.evaluate({market.price_});
    EXPECT_EQ(status.code(), xgraph_execution_status_code::node_failed);
    EXPECT_EQ(status.failed_node(), market.forecast_quote_);
    EXPECT_EQ(status.message(), "input \"forecast quote\" has no value");
    EXPECT_EQ(session.result(market.price_), nullptr);

    // What did succeed is kept.
    ASSERT_TRUE(session.set_input(market.forecast_quote_, 2.0));
    ASSERT_TRUE(session.evaluate({market.price_}).ok());
    EXPECT_DOUBLE_EQ(value_of(session, market.price_), 210.0);
    EXPECT_EQ(market.discount_runs_.load(), 1);
}

TEST(XGraphSession, handle_from_another_graph_is_rejected)
{
    two_curve_market first;
    two_curve_market second;
    xgraph_executor  executor;
    xgraph_session   session(first.graph_, executor);
    EXPECT_FALSE(session.set_input(second.graph_->handle(second.discount_quote_), 1.0));
    ASSERT_TRUE(session.set_input(session.handle(first.discount_quote_), 1.0));
    EXPECT_EQ(value_of(session, first.discount_quote_), 1.0);
}

TEST(XGraphSession, batch_input_update_invalidates_once)
{
    two_curve_market market;
    xgraph_executor  executor;
    xgraph_session   session(market.graph_, executor);
    ASSERT_TRUE(session.set_input(market.discount_quote_, 1.0));
    ASSERT_TRUE(session.set_input(market.forecast_quote_, 2.0));
    ASSERT_TRUE(session.evaluate({market.price_}).ok());
    EXPECT_EQ(market.price_runs_.load(), 1);

    ASSERT_TRUE(session.set_inputs({{market.discount_quote_, 3.0}, {market.forecast_quote_, 4.0}}));
    EXPECT_EQ(session.result(market.price_), nullptr);
    ASSERT_TRUE(session.evaluate({market.price_}).ok());
    EXPECT_EQ(market.price_runs_.load(), 2);
    EXPECT_FALSE(session.set_inputs({{market.discount_, 1.0}}));
}

TEST(XGraphSession, evaluate_can_use_another_executor)
{
    two_curve_market market;
    xgraph_executor  first;
    xgraph_executor  second(xgraph_executor_options{2});
    xgraph_session   session(market.graph_, first);
    ASSERT_TRUE(session.set_input(market.discount_quote_, 1.0));
    ASSERT_TRUE(session.set_input(market.forecast_quote_, 2.0));
    ASSERT_TRUE(session.evaluate(second, {market.price_}).ok());
    EXPECT_EQ(market.price_runs_.load(), 1);
}

TEST(XGraphSession, rejects_nodes_that_are_not_inputs_or_not_in_the_graph)
{
    two_curve_market market;
    xgraph_executor  executor;
    xgraph_session   session(market.graph_, executor);
    const node_id    outside = market.graph_->node_count();
    EXPECT_FALSE(session.set_input(market.discount_, 1.0));
    EXPECT_FALSE(session.set_input(outside, 1.0));
    EXPECT_EQ(session.result(outside), nullptr);

    ASSERT_TRUE(session.set_input(market.discount_quote_, 1.0));
    const xgraph_execution_status status = session.evaluate({market.discount_, outside});
    EXPECT_EQ(status.code(), xgraph_execution_status_code::invalid_target);
    EXPECT_EQ(status.failed_node(), outside);
    EXPECT_EQ(market.discount_runs_.load(), 0);
}

namespace
{

/// A random graph, and a plain single-threaded model of what a session on it
/// must hold and must run.
class random_session
{
public:
    random_session(std::uint32_t seed, xgraph_executor& executor)
        : random_(seed), inputs_(1 + pick(5)), dependencies_(inputs_ + 4 + pick(56)),
          input_values_(inputs_, 0), up_to_date_(dependencies_.size(), 0),
          runs_(std::make_shared<std::vector<std::atomic<int>>>(dependencies_.size()))
    {
        xgraph_builder builder;
        for (node_id id = 0; id < dependencies_.size(); ++id)
        {
            if (id < inputs_)
            {
                builder.add_input("input");
                continue;
            }
            builder.add_node("node",
                [id, runs = runs_, broken = broken_](
                    const std::vector<std::any>& inputs) -> std::any
                {
                    ++(*runs)[id];
                    if (*broken == id)
                    {
                        throw std::runtime_error("broken");
                    }
                    std::uint64_t value = id;
                    for (const std::any& input : inputs)
                    {
                        value = combine(value, std::any_cast<std::uint64_t>(input));
                    }
                    return value;
                });
            for (std::size_t n = 1 + pick(4); n > 0; --n)
            {
                dependencies_[id].push_back(pick(id));
                builder.depends_on(id, dependencies_[id].back());
            }
        }
        std::shared_ptr<xgraph_dependency_graph> g;
        EXPECT_TRUE(builder.build(g).ok());
        session_ = std::make_unique<xgraph_session>(g, executor);
        for (node_id input = 0; input < inputs_; ++input)
        {
            change_input(input);
        }
    }

    /// Changes some inputs, maybe breaks a node, evaluates random targets and
    /// compares the session with the model.
    void step()
    {
        for (std::size_t n = pick(3); n > 0; --n)
        {
            change_input(pick(inputs_));
        }
        *broken_ = pick(5) == 0 ? pick(dependencies_.size()) : dependencies_.size();

        std::vector<node_id> targets;
        for (std::size_t n = 1 + pick(3); n > 0; --n)
        {
            targets.push_back(pick(dependencies_.size()));
        }
        check(targets, session_->evaluate(targets));
    }

private:
    static std::uint64_t combine(std::uint64_t left, std::uint64_t right)
    {
        return (left ^ right) * 1099511628211ULL + 17;
    }

    std::size_t pick(std::size_t count) { return random_() % count; }

    void change_input(node_id input)
    {
        input_values_[input] = random_();
        EXPECT_TRUE(session_->set_input(input, input_values_[input]));
        std::vector<char> changed(dependencies_.size(), 0);
        changed[input] = 1;
        for (node_id id = inputs_; id < dependencies_.size(); ++id)
        {
            for (const node_id dependency : dependencies_[id])
            {
                changed[id] = std::max(changed[id], changed[dependency]);
            }
            if (changed[id] != 0)
            {
                up_to_date_[id] = 0;
            }
        }
    }

    void check(const std::vector<node_id>& targets, const xgraph_execution_status& status)
    {
        const std::size_t count = dependencies_.size();
        std::vector<char> needed(count, 0);
        for (const node_id target : targets)
        {
            needed[target] = 1;
        }
        for (node_id id = count; id-- > 0;)
        {
            for (const node_id dependency : dependencies_[id])
            {
                needed[dependency] = std::max(needed[dependency], needed[id]);
            }
        }

        // Dependencies have smaller ids, so one pass computes everything.
        bool                       succeeded = true;
        std::vector<char>          valid(count, 1);
        std::vector<std::uint64_t> values = input_values_;
        values.resize(count);
        for (node_id id = inputs_; id < count; ++id)
        {
            values[id] = id;
            for (const node_id dependency : dependencies_[id])
            {
                values[id] = combine(values[id], values[dependency]);
                valid[id]  = std::min(valid[id], valid[dependency]);
            }
            const bool runs = needed[id] != 0 && up_to_date_[id] == 0 && valid[id] != 0;
            EXPECT_EQ((*runs_)[id].exchange(0), runs ? 1 : 0) << "node " << id;
            if (up_to_date_[id] == 0 && *broken_ == id)
            {
                valid[id] = 0;
            }
            if (runs && valid[id] != 0)
            {
                up_to_date_[id] = 1;
            }
            succeeded = succeeded && (needed[id] == 0 || valid[id] != 0);

            const std::any* result = session_->result(id);
            ASSERT_EQ(result != nullptr, up_to_date_[id] != 0) << "node " << id;
            if (result != nullptr)
            {
                EXPECT_EQ(std::any_cast<std::uint64_t>(*result), values[id]) << "node " << id;
            }
        }
        EXPECT_EQ(status.ok(), succeeded);
        if (!succeeded)
        {
            EXPECT_EQ(status.failed_node(), *broken_);
        }
    }

    std::mt19937                                   random_;
    std::size_t                                    inputs_;
    std::vector<std::vector<node_id>>              dependencies_;
    std::vector<std::uint64_t>                     input_values_;
    std::vector<char>                              up_to_date_;
    std::shared_ptr<std::vector<std::atomic<int>>> runs_;
    std::shared_ptr<node_id>                       broken_ = std::make_shared<node_id>(0);
    std::unique_ptr<xgraph_session>                session_;
};

}  // namespace

// Whatever the graph and the order of changes, failures and requests, a
// session holds the same values as a full recomputation and runs exactly the
// nodes that are needed and out of date.
TEST(XGraphSession, matches_a_full_recomputation_on_random_graphs)
{
    xgraph_executor executor(xgraph_executor_options{4, {}, {}});
    for (std::uint32_t seed = 0; seed < 200 && !HasFailure(); ++seed)
    {
        SCOPED_TRACE("seed " + std::to_string(seed));
        random_session session(seed, executor);
        for (int step = 0; step < 12; ++step)
        {
            session.step();
        }
    }
}
