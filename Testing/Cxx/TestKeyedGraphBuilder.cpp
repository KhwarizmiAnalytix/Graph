// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include <any>
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "XGraphTest.h"
#include "dependency_graph.h"
#include "graph_executor.h"
#include "graph_types.h"
#include "keyed_graph_builder.h"

using namespace xgraph;

// B depends on A purely because its resolve_fn calls ctx.resolve("A", ...)
// -- no explicit depends_on() call is made by the caller.
TEST(KeyedGraphBuilder, resolving_a_dependency_records_the_edge)
{
    keyed_graph_builder<std::string> kb;

    keyed_graph_builder<std::string>::resolver_fn resolve_a = [](const std::string&,
                                                                  keyed_graph_builder<std::string>&,
                                                                  std::string& out_name,
                                                                  node_work&   out_work)
    {
        out_name = "A";
        out_work = [](const std::vector<std::any>&) -> std::any { return 2; };
        return graph_status::success();
    };
    keyed_graph_builder<std::string>::resolver_fn resolve_b =
        [&](const std::string&,
            keyed_graph_builder<std::string>& ctx,
            std::string&                      out_name,
            node_work&                        out_work)
    {
        node_id      dep_a;
        graph_status status = ctx.resolve("A", resolve_a, dep_a);
        if (!status.ok())
        {
            return status;
        }
        out_name = "B";
        out_work = [](const std::vector<std::any>& inputs) -> std::any
        { return std::any_cast<int>(inputs[0]) * 10; };
        return graph_status::success();
    };

    node_id a;
    node_id b;
    ASSERT_TRUE(kb.resolve("A", resolve_a, a).ok());
    ASSERT_TRUE(kb.resolve("B", resolve_b, b).ok());

    std::shared_ptr<dependency_graph> g;
    ASSERT_TRUE(kb.build(g).ok());
    ASSERT_EQ(g->node_count(), 2U);
    EXPECT_EQ(g->node_at(b).dependencies_, (std::vector<node_id>{a}));

    graph_executor                        executor;
    std::unordered_map<node_id, std::any> results;
    ASSERT_TRUE(executor.run(*g, results).ok());
    EXPECT_EQ(std::any_cast<int>(results.at(a)), 2);
    EXPECT_EQ(std::any_cast<int>(results.at(b)), 20);
}

// C and D both depend on shared key "S". "S" must be resolved (and its
// resolve_fn invoked) exactly once, and both C and D must end up with an
// edge to the same node_id.
TEST(KeyedGraphBuilder, resolving_the_same_key_twice_is_memoized)
{
    keyed_graph_builder<std::string> kb;
    std::atomic<int>                 shared_resolve_count{0};

    keyed_graph_builder<std::string>::resolver_fn resolve_shared =
        [&](const std::string&,
            keyed_graph_builder<std::string>&,
            std::string& out_name,
            node_work&   out_work)
    {
        ++shared_resolve_count;
        out_name = "S";
        out_work = [](const std::vector<std::any>&) -> std::any { return 7; };
        return graph_status::success();
    };
    auto resolve_dependent = [&](const std::string& name)
    {
        return [&, name = std::string(name)](const std::string&,
                   keyed_graph_builder<std::string>& ctx,
                   std::string&                      out_name,
                   node_work&                        out_work)
        {
            node_id      shared;
            graph_status status = ctx.resolve("S", resolve_shared, shared);
            if (!status.ok())
            {
                return status;
            }
            out_name = name;
            out_work = [](const std::vector<std::any>& inputs) -> std::any
            { return std::any_cast<int>(inputs[0]) + 1; };
            return graph_status::success();
        };
    };

    node_id c;
    node_id d;
    ASSERT_TRUE(kb.resolve("C", resolve_dependent("C"), c).ok());
    ASSERT_TRUE(kb.resolve("D", resolve_dependent("D"), d).ok());

    EXPECT_EQ(shared_resolve_count.load(), 1);

    std::shared_ptr<dependency_graph> g;
    ASSERT_TRUE(kb.build(g).ok());
    ASSERT_EQ(g->node_count(), 3U);  // S, C, D -- not S resolved twice.
    ASSERT_EQ(g->node_at(c).dependencies_.size(), 1U);
    ASSERT_EQ(g->node_at(d).dependencies_.size(), 1U);
    EXPECT_EQ(g->node_at(c).dependencies_[0], g->node_at(d).dependencies_[0]);
}

// A's resolve_fn resolves B, whose resolve_fn resolves A again: an
// unbounded recursion that resolve() must reject instead of recursing
// forever.
TEST(KeyedGraphBuilder, resolution_cycle_is_rejected)
{
    keyed_graph_builder<std::string> kb;

    keyed_graph_builder<std::string>::resolver_fn resolve_a;
    keyed_graph_builder<std::string>::resolver_fn resolve_b;
    resolve_a =
        [&](const std::string&, keyed_graph_builder<std::string>& ctx, std::string&, node_work&)
    {
        node_id dep;
        return ctx.resolve("B", resolve_b, dep);
    };
    resolve_b =
        [&](const std::string&, keyed_graph_builder<std::string>& ctx, std::string&, node_work&)
    {
        node_id dep;
        return ctx.resolve("A", resolve_a, dep);
    };

    node_id            a;
    const graph_status status = kb.resolve("A", resolve_a, a);

    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), graph_build_status_code::cycle_detected);
}

// A dependency's resolve_fn failing (for a reason unrelated to a cycle)
// must propagate up through the resolve() call that depends on it, without
// adding any node for either key.
TEST(KeyedGraphBuilder, dependency_resolution_failure_propagates)
{
    keyed_graph_builder<std::string> kb;

    keyed_graph_builder<std::string>::resolver_fn resolve_missing =
        [](const std::string&, keyed_graph_builder<std::string>&, std::string&, node_work&)
    {
        return graph_status::failure(graph_build_status_code::unknown_node_reference, "no builder");
    };
    keyed_graph_builder<std::string>::resolver_fn resolve_dependent =
        [&](const std::string&,
            keyed_graph_builder<std::string>& ctx,
            std::string&                      out_name,
            node_work&                        out_work)
    {
        node_id      dep;
        graph_status status = ctx.resolve("missing", resolve_missing, dep);
        if (!status.ok())
        {
            return status;
        }
        out_name = "unused";
        out_work = [](const std::vector<std::any>&) -> std::any { return 0; };
        return graph_status::success();
    };

    node_id            id;
    const graph_status status = kb.resolve("dependent", resolve_dependent, id);

    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), graph_build_status_code::unknown_node_reference);

    std::shared_ptr<dependency_graph> g;
    ASSERT_TRUE(kb.build(g).ok());
    EXPECT_EQ(g->node_count(), 0U);
}

// A diamond assembled purely through nested resolve() calls (no explicit
// depends_on()) still executes to the correct combined result -- the
// end-to-end trace-then-execute story this class exists for.
TEST(KeyedGraphBuilder, diamond_traced_through_resolve_executes_correctly)
{
    keyed_graph_builder<std::string> kb;

    keyed_graph_builder<std::string>::resolver_fn resolve_base =
        [](const std::string&,
            keyed_graph_builder<std::string>&,
            std::string& out_name,
            node_work&   out_work)
    {
        out_name = "base";
        out_work = [](const std::vector<std::any>&) -> std::any { return 2; };
        return graph_status::success();
    };
    auto make_multiplier = [&](const std::string& name, int factor)
    {
        return [&, name = std::string(name), factor](const std::string&,
                   keyed_graph_builder<std::string>& ctx,
                   std::string&                      out_name,
                   node_work&                        out_work)
        {
            node_id      base;
            graph_status status = ctx.resolve("base", resolve_base, base);
            if (!status.ok())
            {
                return status;
            }
            out_name = name;
            out_work = [factor](const std::vector<std::any>& inputs) -> std::any
            { return std::any_cast<int>(inputs[0]) * factor; };
            return graph_status::success();
        };
    };
    keyed_graph_builder<std::string>::resolver_fn resolve_times10  = make_multiplier("x10", 10);
    keyed_graph_builder<std::string>::resolver_fn resolve_times100 = make_multiplier("x100", 100);
    keyed_graph_builder<std::string>::resolver_fn resolve_sum =
        [&](const std::string&,
            keyed_graph_builder<std::string>& ctx,
            std::string&                      out_name,
            node_work&                        out_work)
    {
        node_id      times10;
        node_id      times100;
        graph_status status = ctx.resolve("x10", resolve_times10, times10);
        if (!status.ok())
        {
            return status;
        }
        status = ctx.resolve("x100", resolve_times100, times100);
        if (!status.ok())
        {
            return status;
        }
        out_name = "sum";
        out_work = [](const std::vector<std::any>& inputs) -> std::any
        { return std::any_cast<int>(inputs[0]) + std::any_cast<int>(inputs[1]); };
        return graph_status::success();
    };

    node_id sum;
    ASSERT_TRUE(kb.resolve("sum", resolve_sum, sum).ok());

    std::shared_ptr<dependency_graph> g;
    ASSERT_TRUE(kb.build(g).ok());
    ASSERT_EQ(g->node_count(), 4U);  // base, x10, x100, sum

    graph_executor                        executor;
    std::unordered_map<node_id, std::any> results;
    ASSERT_TRUE(executor.run(*g, results).ok());
    EXPECT_EQ(std::any_cast<int>(results.at(sum)), 220);
}

// Models the market-data-builder pattern this class is designed to replace:
// a cross-currency discount curve (build_curve<discount_curve_id> in a
// pretorian-style curve_calibration_gb.cxx) whose calibration instruments
// need a foreign-currency discount curve and an FX spot rate, but where
// discovering those needs is itself a "do { ids = discover(...); ... }
// while (!ids.empty())" loop: the FX leg is visible on the first pass, and
// only once it's accounted for does the walk reveal that the foreign
// discount curve is needed too. Exercises resolve() called repeatedly, with
// a changing key set, from inside a single resolver_fn -- and that the
// resulting node still executes to the right calibrated value.
TEST(KeyedGraphBuilder, discount_curve_style_iterative_discovery_resolves_and_executes)
{
    keyed_graph_builder<std::string> kb;

    keyed_graph_builder<std::string>::resolver_fn resolve_usd_discount =
        [](const std::string&,
            keyed_graph_builder<std::string>&,
            std::string& out_name,
            node_work&   out_work)
    {
        out_name = "USD_DISCOUNT";
        // Stands in for a single-currency bootstrap producing a discount factor.
        out_work = [](const std::vector<std::any>&) -> std::any { return 100.0; };
        return graph_status::success();
    };
    keyed_graph_builder<std::string>::resolver_fn resolve_eurusd_fx =
        [](const std::string&,
            keyed_graph_builder<std::string>&,
            std::string& out_name,
            node_work&   out_work)
    {
        out_name = "EURUSD_FX";
        out_work = [](const std::vector<std::any>&) -> std::any { return 1.1; };
        return graph_status::success();
    };
    const std::unordered_map<std::string, keyed_graph_builder<std::string>::resolver_fn>
        leaf_resolvers = {{"USD_DISCOUNT", resolve_usd_discount}, {"EURUSD_FX", resolve_eurusd_fx}};

    keyed_graph_builder<std::string>::resolver_fn resolve_eur_discount =
        [&](const std::string&,
            keyed_graph_builder<std::string>& ctx,
            std::string&                      out_name,
            node_work&                        out_work)
    {
        // Discovery reveals more each pass, exactly like
        // curve_calibration::discover() widening what it can see as more of
        // the market becomes known: pass 0 only sees the FX leg, pass 1 (now
        // that FX is accounted for) also sees the foreign discount curve,
        // pass 2 finds nothing new and the loop stops.
        static const std::vector<std::vector<std::string>> discovery_schedule = {
            {"EURUSD_FX"}, {"USD_DISCOUNT"}, {}};

        std::vector<std::string> ids;
        std::size_t              pass = 0;
        do
        {
            ids = discovery_schedule[pass++];
            for (const auto& dep : ids)
            {
                node_id      dep_id;
                graph_status status = ctx.resolve(dep, leaf_resolvers.at(dep), dep_id);
                if (!status.ok())
                {
                    return status;
                }
            }
        } while (!ids.empty());

        out_name = "EUR_DISCOUNT";
        out_work = [](const std::vector<std::any>& inputs) -> std::any
        {
            // inputs arrive in resolve() call order: [EURUSD_FX, USD_DISCOUNT].
            return std::any_cast<double>(inputs[0]) * std::any_cast<double>(inputs[1]);
        };
        return graph_status::success();
    };

    node_id eur;
    ASSERT_TRUE(kb.resolve("EUR_DISCOUNT", resolve_eur_discount, eur).ok());

    std::shared_ptr<dependency_graph> g;
    ASSERT_TRUE(kb.build(g).ok());
    ASSERT_EQ(g->node_count(), 3U);  // EURUSD_FX, USD_DISCOUNT, EUR_DISCOUNT
    ASSERT_EQ(g->node_at(eur).dependencies_.size(), 2U);
    EXPECT_EQ(g->node_at(g->node_at(eur).dependencies_[0]).name_, "EURUSD_FX");
    EXPECT_EQ(g->node_at(g->node_at(eur).dependencies_[1]).name_, "USD_DISCOUNT");

    graph_executor                        executor;
    std::unordered_map<node_id, std::any> results;
    ASSERT_TRUE(executor.run(*g, results).ok());
    EXPECT_DOUBLE_EQ(std::any_cast<double>(results.at(eur)), 110.0);
}

// The same cross-currency discount-curve shape as the test above, but
// disentangled the way resolve_with_discovery() is meant to be used:
// discover_fn only ever answers "what do I still need" (using
// ctx.is_resolved() the same way curve_calibration::discover() uses
// market.contains()), and build_fn only ever answers "what do I compute".
// resolve_with_discovery() itself drives the do-while loop that the test
// above had to hand-roll inside a single resolver_fn -- and, checking
// candidates in order the same way the pretorian-style discover() does,
// USD_DISCOUNT is only revealed once EURUSD_FX is already resolved, without
// either function needing to know that ordering was ever a hand-authored
// schedule.
TEST(KeyedGraphBuilder, discount_curve_style_discovery_and_build_are_disentangled)
{
    using kb_t = keyed_graph_builder<std::string>;
    kb_t kb;

    const kb_t::discover_fn no_further_discovery = [](const std::string&, const kb_t&)
    { return std::vector<std::string>{}; };

    const kb_t::build_fn build_usd_discount =
        [](const std::string&, std::string& out_name, node_work& out_work)
    {
        out_name = "USD_DISCOUNT";
        out_work = [](const std::vector<std::any>&) -> std::any { return 100.0; };
        return graph_status::success();
    };
    const kb_t::build_fn build_eurusd_fx =
        [](const std::string&, std::string& out_name, node_work& out_work)
    {
        out_name = "EURUSD_FX";
        out_work = [](const std::vector<std::any>&) -> std::any { return 1.1; };
        return graph_status::success();
    };

    const kb_t::discover_fn discover_eur_discount = [](const std::string&, const kb_t& ctx)
    {
        if (!ctx.is_resolved("EURUSD_FX"))
        {
            return std::vector<std::string>{"EURUSD_FX"};
        }
        if (!ctx.is_resolved("USD_DISCOUNT"))
        {
            return std::vector<std::string>{"USD_DISCOUNT"};
        }
        return std::vector<std::string>{};
    };
    const kb_t::build_fn build_eur_discount =
        [](const std::string&, std::string& out_name, node_work& out_work)
    {
        out_name = "EUR_DISCOUNT";
        out_work = [](const std::vector<std::any>& inputs) -> std::any
        {
            // inputs arrive in discovery order: [EURUSD_FX, USD_DISCOUNT].
            return std::any_cast<double>(inputs[0]) * std::any_cast<double>(inputs[1]);
        };
        return graph_status::success();
    };

    // Plays the role of GenericBuilder's type-name-keyed registry: looked up
    // once per key encountered, at any recursion depth.
    const kb_t::resolver_provider provider = [&](const std::string& key)
    {
        if (key == "EUR_DISCOUNT")
        {
            return std::make_pair(discover_eur_discount, build_eur_discount);
        }
        if (key == "USD_DISCOUNT")
        {
            return std::make_pair(no_further_discovery, build_usd_discount);
        }
        return std::make_pair(no_further_discovery, build_eurusd_fx);
    };

    node_id eur;
    ASSERT_TRUE(kb.resolve_with_discovery("EUR_DISCOUNT", provider, eur).ok());

    std::shared_ptr<dependency_graph> g;
    ASSERT_TRUE(kb.build(g).ok());
    ASSERT_EQ(g->node_count(), 3U);  // EURUSD_FX, USD_DISCOUNT, EUR_DISCOUNT
    ASSERT_EQ(g->node_at(eur).dependencies_.size(), 2U);
    EXPECT_EQ(g->node_at(g->node_at(eur).dependencies_[0]).name_, "EURUSD_FX");
    EXPECT_EQ(g->node_at(g->node_at(eur).dependencies_[1]).name_, "USD_DISCOUNT");

    graph_executor                        executor;
    std::unordered_map<node_id, std::any> results;
    ASSERT_TRUE(executor.run(*g, results).ok());
    EXPECT_DOUBLE_EQ(std::any_cast<double>(results.at(eur)), 110.0);
}

namespace
{

using keyed_builder = keyed_graph_builder<std::string>;

/// Two trades price off one curve; the curve needs nothing.
/// @p filters_resolved selects how a trade's discover_fn is written: listing
/// the curve on every pass, or only while ctx.is_resolved() is false for it.
keyed_builder::resolver_provider shared_curve_provider(bool filters_resolved)
{
    return [filters_resolved](const std::string& requested)
    {
        const bool                       is_curve = requested == "CURVE";
        const keyed_builder::discover_fn discover =
            [is_curve, filters_resolved](const std::string&, const keyed_builder& ctx)
        {
            if (is_curve || (filters_resolved && ctx.is_resolved("CURVE")))
            {
                return std::vector<std::string>{};
            }
            return std::vector<std::string>{"CURVE"};
        };
        const keyed_builder::build_fn build =
            [is_curve](const std::string& key, std::string& out_name, node_work& out_work)
        {
            out_name = key;
            out_work = [is_curve](const std::vector<std::any>& inputs) -> std::any
            { return is_curve ? 21.0 : 2.0 * std::any_cast<double>(inputs.at(0)); };
            return graph_status::success();
        };
        return std::make_pair(discover, build);
    };
}

}  // namespace

// Every consumer that discovers a shared dependency gets its own edge to the
// one shared node, whether or not an earlier consumer resolved it first, and
// however its discover_fn reports the dependency.
TEST(KeyedGraphBuilder, discovery_records_an_edge_for_every_consumer_of_a_shared_key)
{
    for (const bool filters_resolved : {false, true})
    {
        SCOPED_TRACE(filters_resolved);
        keyed_builder                          kb;
        const keyed_builder::resolver_provider provider = shared_curve_provider(filters_resolved);

        node_id first;
        node_id second;
        ASSERT_TRUE(kb.resolve_with_discovery("TRADE_1", provider, first).ok());
        ASSERT_TRUE(kb.resolve_with_discovery("TRADE_2", provider, second).ok());

        std::shared_ptr<dependency_graph> g;
        ASSERT_TRUE(kb.build(g).ok());
        ASSERT_EQ(g->node_count(), 3U);  // CURVE, TRADE_1, TRADE_2
        ASSERT_EQ(g->dependency_count(first), 1U);
        ASSERT_EQ(g->dependency_count(second), 1U);
        EXPECT_EQ(g->node_at(first).dependencies_[0], g->node_at(second).dependencies_[0]);

        graph_executor                        executor;
        std::unordered_map<node_id, std::any> results;
        ASSERT_TRUE(executor.run(*g, results).ok());
        EXPECT_DOUBLE_EQ(std::any_cast<double>(results.at(first)), 42.0);
        EXPECT_DOUBLE_EQ(std::any_cast<double>(results.at(second)), 42.0);
    }
}

// is_resolved() answers for the key being resolved while a resolution is in
// flight, and for the whole builder otherwise.
TEST(KeyedGraphBuilder, is_resolved_answers_for_the_key_being_resolved)
{
    keyed_builder                    kb;
    const keyed_builder::resolver_fn leaf =
        [](const std::string& key, keyed_builder&, std::string& out_name, node_work& out_work)
    {
        out_name = key;
        out_work = [](const std::vector<std::any>&) -> std::any { return 1; };
        return graph_status::success();
    };

    node_id leaf_id;
    EXPECT_FALSE(kb.is_resolved("LEAF"));
    ASSERT_TRUE(kb.resolve("LEAF", leaf, leaf_id).ok());
    EXPECT_TRUE(kb.is_resolved("LEAF"));

    bool    before = true;
    bool    after  = false;
    node_id consumer_id;
    ASSERT_TRUE(
        kb.resolve(
              "CONSUMER",
              [&](const std::string&,
                  keyed_builder& ctx,
                  std::string&   out_name,
                  node_work&     out_work)
              {
                  before = ctx.is_resolved("LEAF");
                  node_id            dependency;
                  const graph_status status = ctx.resolve("LEAF", leaf, dependency);
                  after                     = ctx.is_resolved("LEAF");
                  out_name                  = "CONSUMER";
                  out_work = [](const std::vector<std::any>&) -> std::any { return 2; };
                  return status;
              },
              consumer_id)
            .ok());
    EXPECT_FALSE(before);
    EXPECT_TRUE(after);
    EXPECT_TRUE(kb.is_resolved("LEAF"));
}

// A resolver that throws, at any depth, must leave the builder as it was: a
// retry resolves the key instead of reporting a cycle that does not exist,
// and records no edge left over from the abandoned attempt.
TEST(KeyedGraphBuilder, throwing_resolver_can_be_retried)
{
    keyed_builder              kb;
    bool                       fail = true;
    keyed_builder::resolver_fn resolver;
    resolver = [&](const std::string& key,
                   keyed_builder&     ctx,
                   std::string&       out_name,
                   node_work&         out_work) -> graph_status
    {
        if (key == "TRADE")
        {
            for (const char* dependency : {"FX", "CURVE"})
            {
                node_id      id;
                graph_status status = ctx.resolve(dependency, resolver, id);
                if (!status.ok())
                {
                    return status;
                }
            }
        }
        if (key == "CURVE" && fail)
        {
            throw std::invalid_argument("bad convention");
        }
        out_name = key;
        out_work = [](const std::vector<std::any>& inputs) -> std::any
        { return static_cast<int>(inputs.size()); };
        return graph_status::success();
    };

    node_id trade;
    EXPECT_THROW((void)kb.resolve("TRADE", resolver, trade), std::invalid_argument);
    EXPECT_FALSE(kb.is_resolved("CURVE"));
    EXPECT_FALSE(kb.is_resolved("TRADE"));

    fail                      = false;
    const graph_status status = kb.resolve("TRADE", resolver, trade);
    ASSERT_TRUE(status.ok()) << status.message();

    std::shared_ptr<dependency_graph> g;
    ASSERT_TRUE(kb.build(g).ok());
    ASSERT_EQ(g->node_count(), 3U);  // FX, CURVE, TRADE
    ASSERT_EQ(g->dependency_count(trade), 2U);
    EXPECT_EQ(g->node_at(g->node_at(trade).dependencies_[0]).name_, "FX");
    EXPECT_EQ(g->node_at(g->node_at(trade).dependencies_[1]).name_, "CURVE");
}

namespace
{

using int_builder = keyed_graph_builder<int>;

node_work constant_work()
{
    return [](const std::vector<std::any>&) -> std::any { return 1; };
}

}  // namespace

// Every key of a ladder needs the two keys below it and tries both before it
// fails, so that all missing inputs are found. Without a memory of failed
// keys the calls double every other level: this ladder took 392,835.
TEST(KeyedGraphBuilder, failed_key_is_resolved_once_per_request)
{
    constexpr int            kDepth = 25;
    int_builder              kb;
    std::size_t              calls        = 0;
    bool                     leaf_missing = true;
    int_builder::resolver_fn resolver;
    resolver = [&](const int& key, int_builder& ctx, std::string&, node_work& out_work)
    {
        ++calls;
        if (key <= 0)
        {
            out_work = constant_work();
            return leaf_missing ? graph_status::failure(
                                      graph_build_status_code::unknown_node_reference, "no quote")
                                : graph_status::success();
        }
        node_id      dependency;
        graph_status first  = ctx.resolve(key - 1, resolver, dependency);
        graph_status second = ctx.resolve(key - 2, resolver, dependency);
        out_work            = constant_work();
        return first.ok() ? second : first;
    };

    node_id      id;
    graph_status status = kb.resolve(kDepth, resolver, id);
    EXPECT_EQ(status.code(), graph_build_status_code::unknown_node_reference);
    EXPECT_EQ(status.message(), "no quote");
    EXPECT_EQ(calls, static_cast<std::size_t>(kDepth) + 2);  // keys -1 to kDepth

    // The failure is forgotten once the request ends: with the quote present,
    // the same builder resolves the same key.
    leaf_missing = false;
    calls        = 0;
    status       = kb.resolve(kDepth, resolver, id);
    EXPECT_TRUE(status.ok()) << status.message();
    EXPECT_EQ(calls, static_cast<std::size_t>(kDepth) + 2);
}

// X needs Y, which fails only because A is in progress above it. A does
// without X and resolves, after which X is a valid key and must not be
// reported as failed.
TEST(KeyedGraphBuilder, failure_caused_by_a_cycle_is_not_remembered_once_it_is_gone)
{
    keyed_builder              kb;
    keyed_builder::resolver_fn resolver;
    std::string                cycle;
    resolver =
        [&](const std::string& key, keyed_builder& ctx, std::string& out_name, node_work& out_work)
    {
        node_id dependency;
        out_name = key;
        out_work = constant_work();
        if (key == "ROOT")
        {
            graph_status status = ctx.resolve("A", resolver, dependency);
            return status.ok() ? ctx.resolve("B", resolver, dependency) : status;
        }
        if (key == "B")  // reaches X at the same depth as A did
        {
            return ctx.resolve("X", resolver, dependency);
        }
        if (key == "X" || key == "Y")
        {
            return ctx.resolve(key == "X" ? "Y" : "A", resolver, dependency);
        }
        cycle = ctx.resolve("X", resolver, dependency).message();
        return graph_status::success();
    };

    node_id            root;
    const graph_status status = kb.resolve("ROOT", resolver, root);
    EXPECT_TRUE(status.ok()) << status.message();
    EXPECT_NE(cycle.find("A -> X -> Y -> A"), std::string::npos) << cycle;

    std::shared_ptr<dependency_graph> g;
    ASSERT_TRUE(kb.build(g).ok());
    EXPECT_EQ(g->node_count(), 5U);
}

namespace
{

/// A key type that only a with_key_names() function can put in a message.
struct curve_key
{
    int  id_;
    bool operator==(const curve_key& other) const { return id_ == other.id_; }
};

struct curve_key_hash
{
    std::size_t operator()(const curve_key& key) const { return std::hash<int>()(key.id_); }
};

}  // namespace

template <> struct std::hash<curve_key> : curve_key_hash
{
};

// The message names the keys on the cycle, and only those: 0 leads to it.
TEST(KeyedGraphBuilder, cycle_message_names_the_keys_on_the_cycle)
{
    const auto next = [](int id) { return id == 3 ? 1 : id + 1; };  // 0, 1, 2, 3, 1

    int_builder              numbers;
    int_builder::resolver_fn number;
    number = [&](const int& key, int_builder& ctx, std::string&, node_work&)
    {
        node_id dependency;
        return ctx.resolve(next(key), number, dependency);
    };
    node_id id;
    EXPECT_NE(
        numbers.resolve(0, number, id).message().find(": 1 -> 2 -> 3 -> 1"), std::string::npos);

    keyed_graph_builder<curve_key>              curves;
    keyed_graph_builder<curve_key>::resolver_fn curve;
    curve = [&](const curve_key& key, keyed_graph_builder<curve_key>& ctx, std::string&, node_work&)
    {
        node_id dependency;
        return ctx.resolve(curve_key{next(key.id_)}, curve, dependency);
    };
    const graph_status unnamed = curves.resolve(curve_key{0}, curve, id);
    EXPECT_EQ(unnamed.code(), graph_build_status_code::cycle_detected);
    EXPECT_EQ(unnamed.message().find("->"), std::string::npos);

    curves.with_key_names([](const curve_key& key) { return "curve " + std::to_string(key.id_); });
    EXPECT_NE(curves.resolve(curve_key{0}, curve, id)
                  .message()
                  .find(": curve 1 -> curve 2 -> curve 3 -> curve 1"),
        std::string::npos);
}

// Discovery that never ends is an error, not a stack overflow, and a chain of
// exactly the maximum depth still resolves.
TEST(KeyedGraphBuilder, depth_limit_stops_unbounded_discovery)
{
    int_builder::resolver_fn endless;
    endless = [&](const int& key, int_builder& ctx, std::string&, node_work&)
    {
        node_id dependency;
        return ctx.resolve(key + 1, endless, dependency);
    };
    int_builder        unbounded;
    node_id            id;
    const graph_status status = unbounded.resolve(0, endless, id);
    EXPECT_EQ(status.code(), graph_build_status_code::depth_limit_exceeded);
    EXPECT_NE(status.message().find("at \"" + std::to_string(int_builder::kDefaultMaxDepth) + "\""),
        std::string::npos)
        << status.message();

    int_builder::resolver_fn countdown;
    countdown = [&](const int& key, int_builder& ctx, std::string&, node_work& out_work)
    {
        out_work = constant_work();
        node_id dependency;
        return key == 1 ? graph_status::success() : ctx.resolve(key - 1, countdown, dependency);
    };
    int_builder limited;
    limited.with_max_depth(4);
    EXPECT_EQ(
        limited.resolve(5, countdown, id).code(), graph_build_status_code::depth_limit_exceeded);
    EXPECT_TRUE(limited.resolve(4, countdown, id).ok());
}

// The default limit must be reached before the stack is, on a secondary thread
// too: its stack is 512 KB on macOS and 1 MB on Windows.
TEST(KeyedGraphBuilder, default_depth_fits_the_stack_of_a_thread)
{
    std::vector<graph_build_status_code> codes;
    std::thread(
        [&codes]
        {
            node_id                  id = 0;
            int_builder              direct;
            int_builder::resolver_fn next;
            next = [&next](const int& key, int_builder& ctx, std::string&, node_work&)
            {
                node_id dependency = 0;
                return ctx.resolve(key + 1, next, dependency);
            };
            codes.push_back(direct.resolve(0, next, id).code());

            int_builder                          discovering;
            const int_builder::resolver_provider provider = [](const int&)
            {
                const int_builder::discover_fn discover = [](const int& key, const int_builder&)
                { return std::vector<int>{key + 1}; };
                const int_builder::build_fn build = [](const int&, std::string&, node_work&)
                { return graph_status::success(); };
                return std::make_pair(discover, build);
            };
            codes.push_back(discovering.resolve_with_discovery(0, provider, id).code());
        })
        .join();
    EXPECT_EQ(codes, std::vector(2, graph_build_status_code::depth_limit_exceeded));
}

// Key 2 is first reached at the limit, where its own dependency does not fit,
// and then directly from the root, where it does.
TEST(KeyedGraphBuilder, key_beyond_the_depth_limit_resolves_from_a_shorter_path)
{
    int_builder              kb;
    int_builder::resolver_fn resolver;
    std::vector<int>         codes;
    resolver = [&](const int& key, int_builder& ctx, std::string&, node_work& out_work)
    {
        out_work = constant_work();
        node_id dependency;
        if (key == 0)
        {
            codes.push_back(static_cast<int>(ctx.resolve(1, resolver, dependency).code()));
            return ctx.resolve(2, resolver, dependency);
        }
        return key == 3 ? graph_status::success() : ctx.resolve(key + 1, resolver, dependency);
    };
    kb.with_max_depth(3);

    node_id            id;
    const graph_status status = kb.resolve(0, resolver, id);
    EXPECT_TRUE(status.ok()) << status.message();
    EXPECT_EQ(
        codes, std::vector<int>{static_cast<int>(graph_build_status_code::depth_limit_exceeded)});
}

// A dependency that discovery cannot build fails its consumer with the
// dependency's own status, and the consumer's build_fn never runs.
TEST(KeyedGraphBuilder, discovery_reports_the_failed_dependency)
{
    keyed_builder                          kb;
    bool                                   trade_built = false;
    const keyed_builder::resolver_provider provider    = [&](const std::string& requested)
    {
        const bool                       is_trade = requested == "TRADE";
        const keyed_builder::discover_fn discover = [is_trade](
                                                        const std::string&, const keyed_builder&)
        { return is_trade ? std::vector<std::string>{"CURVE"} : std::vector<std::string>{}; };
        const keyed_builder::build_fn build = [is_trade, &trade_built](
                                                  const std::string& key, std::string&, node_work&)
        {
            trade_built = trade_built || is_trade;
            return graph_status::failure(
                graph_build_status_code::unknown_node_reference, "no quotes for " + key);
        };
        return std::make_pair(discover, build);
    };

    node_id            id;
    const graph_status status = kb.resolve_with_discovery("TRADE", provider, id);
    EXPECT_EQ(status.code(), graph_build_status_code::unknown_node_reference);
    EXPECT_EQ(status.message(), "no quotes for CURVE");
    EXPECT_FALSE(trade_built);
}

namespace
{
/// A key whose hash fails on request, as one that allocates can.
struct fragile_key
{
    int         value_ = 0;
    static bool fails;

    bool operator==(const fragile_key& other) const { return value_ == other.value_; }
};
bool fragile_key::fails = false;
}  // namespace

template <> struct std::hash<fragile_key>
{
    std::size_t operator()(const fragile_key& key) const
    {
        if (fragile_key::fails)
        {
            throw std::runtime_error("no hash");
        }
        return std::hash<int>{}(key.value_);
    }
};

// Leaving a resolution must not hash the key: that happens while unwinding,
// where a throwing hash would end the process.
TEST(KeyedGraphBuilder, a_throwing_hash_reaches_the_caller)
{
    using builder = keyed_graph_builder<fragile_key>;
    builder              kb;
    builder::resolver_fn resolver;
    resolver = [&](const fragile_key& key, builder& ctx, std::string&, node_work&)
    {
        node_id dependency = 0;
        if (key.value_ > 0)
        {
            return ctx.resolve(fragile_key{key.value_ - 1}, resolver, dependency);
        }
        fragile_key::fails = true;
        return graph_status::success();
    };

    node_id id = 0;
    EXPECT_THROW(kb.resolve(fragile_key{2}, resolver, id), std::runtime_error);

    // Nothing is left in progress, so the same keys resolve once the hash works.
    fragile_key::fails = false;
    resolver           = [&](const fragile_key& key, builder& ctx, std::string&, node_work&)
    {
        node_id dependency = 0;
        return key.value_ > 0 ? ctx.resolve(fragile_key{key.value_ - 1}, resolver, dependency)
                              : graph_status::success();
    };
    EXPECT_TRUE(kb.resolve(fragile_key{2}, resolver, id).ok());
}
