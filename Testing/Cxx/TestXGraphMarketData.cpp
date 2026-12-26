// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include <any>
#include <atomic>
#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "XGraphTest.h"
#include "XGraphTestRun.h"
#include "xgraph_builder.h"
#include "xgraph_call.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_discovery.h"
#include "xgraph_executor.h"
#include "xgraph_types.h"

using namespace xgraph;

// A small market-data graph, discovered from what it prices.
//
// Topology (data flows downward):
//
//   fx_spot      usd_deposit   ois_quotes
//      \            /              |
//       discount_curve        ois_curve
//             \                  /
//              swap_pricing_engine
//                      |
//                  portfolio_npv
//
// Each node is a small value type; results flow as std::any. The point is
// not the math (kept trivially checkable) but that ordinary functions become
// nodes and a multi-threaded executor runs the graph.

namespace
{

struct fx_spot
{
    double rate;
};

struct deposit_quotes
{
    double rate;
    double maturity_years;
};

struct ois_quotes
{
    double fixed_rate;
    int    tenor_count;
};

struct discount_curve
{
    double df_1y;
};

struct ois_curve
{
    double df_1y;
    int    tenor_count;
};

struct pricing_engine
{
    double fx_rate;
    double domestic_df;
    double ois_df;
};

struct portfolio_npv
{
    double value;
};

// What each market-data key needs, in the order of its work's inputs.
std::optional<recipe<std::string>> market_rule(const std::string& key)
{
    using step = recipe<std::string>;
    if (key == "fx_spot")
    {
        return step{key, {}, [](const node_inputs&) -> std::any { return fx_spot{1.08}; }};
    }
    if (key == "usd_deposit")
    {
        return step{
            key, {}, [](const node_inputs&) -> std::any { return deposit_quotes{0.052, 1.0}; }};
    }
    if (key == "ois_quotes")
    {
        return step{key, {}, [](const node_inputs&) -> std::any { return ois_quotes{0.048, 4}; }};
    }
    if (key == "discount_curve")
    {
        return step{key,
            {"fx_spot", "usd_deposit"},
            call(
                [](const fx_spot& fx, const deposit_quotes& dep)
                {
                    // Toy bootstrap: flat DF from the deposit rate, scaled by FX.
                    return discount_curve{std::exp(-dep.rate * dep.maturity_years) * fx.rate};
                })};
    }
    if (key == "ois_curve")
    {
        return step{key,
            {"ois_quotes"},
            call([](const ois_quotes& q)
                { return ois_curve{std::exp(-q.fixed_rate), q.tenor_count}; })};
    }
    if (key == "swap_pricing_engine")
    {
        return step{key,
            {"fx_spot", "discount_curve", "ois_curve"},
            call([](const fx_spot& fx, const discount_curve& dom, const ois_curve& ois)
                { return pricing_engine{fx.rate, dom.df_1y, ois.df_1y}; })};
    }
    if (key == "portfolio_npv")
    {
        // Toy NPV: notional * (domestic DF - OIS DF) in domestic ccy.
        return step{key,
            {"swap_pricing_engine"},
            call([](const pricing_engine& eng)
                { return portfolio_npv{1'000'000.0 * (eng.domestic_df - eng.ois_df)}; })};
    }
    return std::nullopt;
}

// The graph behind the portfolio, found from the sink, and the node of each key.
std::shared_ptr<xgraph_dependency_graph> build_market_graph(
    std::unordered_map<std::string, node_id>& ids, const std::string& broken = {})
{
    const auto rule = [&](const std::string& key)
    {
        auto found = market_rule(key);
        if (found && key == broken)
        {
            found->work_ = [](const node_inputs&) -> std::any
            { throw std::runtime_error("negative deposit rate"); };
        }
        return found;
    };
    const auto found = discover<std::string>({"portfolio_npv"}, rule);
    if (!found.ok())
    {
        return nullptr;
    }
    ids = found.nodes_;
    // discover() hands out a const graph; these tests rebuild nothing.
    return std::const_pointer_cast<xgraph_dependency_graph>(found.graph_);
}

}  // namespace

// The traced graph has the expected shape: 7 nodes, and the sink's inputs
// arrive in declared resolve() order (fx, discount, ois).
TEST(XGraphMarketData, traced_curve_graph_builds_and_executes)
{
    std::unordered_map<std::string, node_id> ids;
    std::shared_ptr<xgraph_dependency_graph> g = build_market_graph(ids);
    ASSERT_NE(g, nullptr);
    ASSERT_EQ(g->node_count(), 7U);

    xgraph_executor                       executor;
    std::unordered_map<node_id, std::any> results;
    ASSERT_TRUE(xgraph_test::run_all(executor, g, results).ok());

    const auto& fx   = std::any_cast<const fx_spot&>(results.at(ids["fx_spot"]));
    const auto& dep  = std::any_cast<const deposit_quotes&>(results.at(ids["usd_deposit"]));
    const auto& ois  = std::any_cast<const ois_quotes&>(results.at(ids["ois_quotes"]));
    const auto& dom  = std::any_cast<const discount_curve&>(results.at(ids["discount_curve"]));
    const auto& oisc = std::any_cast<const ois_curve&>(results.at(ids["ois_curve"]));
    const auto& eng  = std::any_cast<const pricing_engine&>(results.at(ids["swap_pricing_engine"]));
    const auto& npv  = std::any_cast<const portfolio_npv&>(results.at(ids["portfolio_npv"]));

    EXPECT_DOUBLE_EQ(fx.rate, 1.08);
    EXPECT_DOUBLE_EQ(dep.rate, 0.052);
    EXPECT_EQ(ois.tenor_count, 4);

    const double expected_dom = std::exp(-0.052 * 1.0) * 1.08;
    const double expected_ois = std::exp(-0.048);
    EXPECT_DOUBLE_EQ(dom.df_1y, expected_dom);
    EXPECT_DOUBLE_EQ(oisc.df_1y, expected_ois);

    EXPECT_DOUBLE_EQ(eng.fx_rate, 1.08);
    EXPECT_DOUBLE_EQ(eng.domestic_df, expected_dom);
    EXPECT_DOUBLE_EQ(eng.ois_df, expected_ois);

    EXPECT_NEAR(npv.value, 1'000'000.0 * (expected_dom - expected_ois), 1e-9);
}

// The same frozen graph can be executed more than once on the same
// executor (the persistent pool is reused), and results are identical.
TEST(XGraphMarketData, same_graph_runs_repeatedly_on_one_executor)
{
    std::unordered_map<std::string, node_id> ids;
    std::shared_ptr<xgraph_dependency_graph> g = build_market_graph(ids);
    ASSERT_NE(g, nullptr);

    xgraph_executor executor(xgraph_executor_options{/*number_of_threads=*/4});

    double first_npv = 0.0;
    for (int run = 0; run < 3; ++run)
    {
        std::unordered_map<node_id, std::any> results;
        ASSERT_TRUE(xgraph_test::run_all(executor, g, results).ok()) << "run " << run;
        const auto& npv = std::any_cast<const portfolio_npv&>(results.at(ids["portfolio_npv"]));
        if (run == 0)
        {
            first_npv = npv.value;
        }
        else
        {
            EXPECT_DOUBLE_EQ(npv.value, first_npv) << "run " << run;
        }
    }
}

// A failing market-data node (bad quote) propagates: what depends on it is
// skipped and the status names the failed node.
TEST(XGraphMarketData, bad_quote_fails_and_skips_pricing)
{
    std::unordered_map<std::string, node_id> ids;
    std::shared_ptr<xgraph_dependency_graph> g = build_market_graph(ids, "usd_deposit");
    ASSERT_NE(g, nullptr);

    xgraph_executor                       executor;
    std::unordered_map<node_id, std::any> results;
    const xgraph_execution_status         status = xgraph_test::run_all(executor, g, results);

    ASSERT_FALSE(status.ok());
    EXPECT_EQ(status.code(), xgraph_execution_status_code::node_failed);
    EXPECT_EQ(status.failed_node(), ids.at("usd_deposit"));
    EXPECT_NE(status.message().find("negative deposit rate"), std::string::npos);

    ASSERT_EQ(results.size(), 7U);
    EXPECT_FALSE(results.at(ids.at("discount_curve")).has_value());
    EXPECT_FALSE(results.at(ids.at("swap_pricing_engine")).has_value());
    EXPECT_FALSE(results.at(ids.at("portfolio_npv")).has_value());
    // The independent ois branch still ran.
    EXPECT_TRUE(results.at(ids.at("ois_curve")).has_value());
}
