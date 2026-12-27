// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

/*
 * Benchmark suite for the XGraph module's executor: measures the per-run
 * overhead of xgraph_executor (thread-pool reuse, shared results, ready
 * propagation) on graph shapes a realistic caller would build.
 */

#include <benchmark/benchmark.h>

#include <any>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

#include "xgraph_builder.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_executor.h"
#include "xgraph_session.h"
#include "xgraph_types.h"

namespace xgraph
{

namespace
{

// Builds a layered diamond graph: `layers` levels of `width` nodes each.
// Layer 0 are sources; each node in layer L depends on every node in layer
// L-1 (a dense bipartite edge set between adjacent layers). This is the
// shape a batched pipeline (e.g. per-tenor curve nodes feeding a per-tenor
// pricing node) takes, and it stresses fan-in/fan-out and ready propagation.
std::shared_ptr<xgraph_dependency_graph> build_layered_graph(int layers, int width)
{
    xgraph_builder builder;

    std::vector<std::vector<node_id>> layer_ids(layers);
    for (int l = 0; l < layers; ++l)
    {
        layer_ids[l].reserve(width);
        for (int w = 0; w < width; ++w)
        {
            const node_id id = builder.add_node("L" + std::to_string(l) + "_N" + std::to_string(w),
                [](const std::vector<std::any>& inputs) -> std::any
                {
                    int sum = 0;
                    for (const auto& in : inputs)
                    {
                        sum += std::any_cast<int>(in);
                    }
                    return sum + 1;
                });
            layer_ids[l].push_back(id);
        }
    }

    for (int l = 1; l < layers; ++l)
    {
        for (const node_id node : layer_ids[l])
        {
            for (const node_id dep : layer_ids[l - 1])
            {
                builder.depends_on(node, dep);
            }
        }
    }

    std::shared_ptr<xgraph_dependency_graph> g;
    if (!builder.build(g).ok())
    {
        return nullptr;
    }
    return g;
}

// Builds a wide graph of `count` fully independent nodes -- the worst case
// for scheduling overhead (maximal parallelism, no dependency structure to
// prune the ready set).
std::shared_ptr<xgraph_dependency_graph> build_independent_graph(int count)
{
    xgraph_builder builder;
    for (int i = 0; i < count; ++i)
    {
        builder.add_node("n" + std::to_string(i),
            [i](const std::vector<std::any>&) -> std::any { return i * i; });
    }
    std::shared_ptr<xgraph_dependency_graph> g;
    if (!builder.build(g).ok())
    {
        return nullptr;
    }
    return g;
}

// Evaluates `targets` in a new session on every iteration.
void evaluate_repeatedly(benchmark::State&          state,
    const std::shared_ptr<xgraph_dependency_graph>& g,
    const std::vector<node_id>&                     targets,
    int                                             threads,
    const xgraph_evaluate_options&                  options = {})
{
    xgraph_executor executor(xgraph_executor_options{threads});

    for (auto _ : state)
    {
        xgraph_session                session(g, executor);
        const xgraph_execution_status status = session.evaluate(targets, options);
        // Consume the status so the run is not optimized away.
        if (!status.ok())
        {
            state.SkipWithError("evaluation failed");
            break;
        }
        benchmark::ClobberMemory();
    }
}

void run_graph(
    benchmark::State& state, const std::shared_ptr<xgraph_dependency_graph>& g, int threads)
{
    std::vector<node_id> targets(g->node_count());
    std::iota(targets.begin(), targets.end(), node_id{0});
    evaluate_repeatedly(state, g, targets, threads);

    state.SetItemsProcessed(state.iterations() * static_cast<int64_t>(g->node_count()));
    state.counters["nodes"] = static_cast<double>(g->node_count());
}

}  // namespace

// Small graph, single worker: isolates per-run executor overhead on a
// shape small enough that thread startup would dominate if the pool were
// not persistent.
static void BM_Graph_SmallDiamond_SingleThread(benchmark::State& state)
{
    static std::shared_ptr<xgraph_dependency_graph> g = build_layered_graph(4, 4);
    run_graph(state, g, 1);
}
BENCHMARK(BM_Graph_SmallDiamond_SingleThread);

// Same small graph, multi-threaded: measures the marginal cost of pushing
// work across the persistent pool.
static void BM_Graph_SmallDiamond_MultiThread(benchmark::State& state)
{
    static std::shared_ptr<xgraph_dependency_graph> g = build_layered_graph(4, 4);
    run_graph(state, g, 4);
}
BENCHMARK(BM_Graph_SmallDiamond_MultiThread);

// Wide independent graph: maximal parallelism, stresses the ready queue and
// per-node scheduling cost with no dependency pruning.
static void BM_Graph_WideIndependent_MultiThread(benchmark::State& state)
{
    static std::shared_ptr<xgraph_dependency_graph> g = build_independent_graph(64);
    run_graph(state, g, 4);
}
BENCHMARK(BM_Graph_WideIndependent_MultiThread);

// Deeper pipeline: more layers of dependency propagation, stresses the
// ready-propagation path (push_dependent's continuation chaining).
static void BM_Graph_DeepPipeline_MultiThread(benchmark::State& state)
{
    static std::shared_ptr<xgraph_dependency_graph> g = build_layered_graph(8, 8);
    run_graph(state, g, 4);
}
BENCHMARK(BM_Graph_DeepPipeline_MultiThread);

// A graph where half the nodes are not needed for the target: only the live
// half is scheduled, and intermediates are released.
static void BM_Graph_PrunedHalf(benchmark::State& state)
{
    // Two independent 4x4 layered halves; only the first feeds the sink.
    static std::shared_ptr<xgraph_dependency_graph> g = []()
    {
        xgraph_builder                    builder;
        std::vector<std::vector<node_id>> layers(4);
        for (int l = 0; l < 4; ++l)
        {
            for (int w = 0; w < 4; ++w)
            {
                const node_id id =
                    builder.add_node("L" + std::to_string(l) + "_N" + std::to_string(w),
                        [](const std::vector<std::any>& inputs) -> std::any
                        {
                            int sum = 0;
                            for (const auto& in : inputs)
                            {
                                sum += std::any_cast<int>(in);
                            }
                            return sum + 1;
                        });
                layers[l].push_back(id);
            }
        }
        for (int l = 1; l < 4; ++l)
        {
            for (const node_id node : layers[l])
            {
                for (const node_id dep : layers[l - 1])
                {
                    builder.depends_on(node, dep);
                }
            }
        }
        // A second, fully independent 4x4 half that no sink needs.
        std::vector<std::vector<node_id>> dead(4);
        for (int l = 0; l < 4; ++l)
        {
            for (int w = 0; w < 4; ++w)
            {
                const node_id id =
                    builder.add_node("D" + std::to_string(l) + "_N" + std::to_string(w),
                        [](const std::vector<std::any>& inputs) -> std::any
                        {
                            int sum = 0;
                            for (const auto& in : inputs)
                            {
                                sum += std::any_cast<int>(in);
                            }
                            return sum + 1;
                        });
                dead[l].push_back(id);
            }
        }
        for (int l = 1; l < 4; ++l)
        {
            for (const node_id node : dead[l])
            {
                for (const node_id dep : dead[l - 1])
                {
                    builder.depends_on(node, dep);
                }
            }
        }
        std::shared_ptr<xgraph_dependency_graph> out;
        if (!builder.build(out).ok())
        {
            return std::shared_ptr<xgraph_dependency_graph>(nullptr);
        }
        return out;
    }();

    if (!g)
    {
        state.SkipWithError("failed to build graph");
        return;
    }

    // Target = last node of the live half (id 15).
    xgraph_evaluate_options options;
    options.keep_only_targets = true;
    evaluate_repeatedly(state, g, {15}, 4, options);

    // Only the 16 live-half nodes ran, not all 32.
    state.SetItemsProcessed(state.iterations() * 16);
    state.counters["nodes_total"] = 32.0;
    state.counters["nodes_run"]   = 16.0;
}
BENCHMARK(BM_Graph_PrunedHalf);

// A wide graph where only one input changes: 64 inputs, each feeding its own
// sink, and one of them set again before each evaluation of all sinks. The 63
// results that stay valid are neither recomputed nor copied.
static void BM_Graph_Session_OneChangedInput(benchmark::State& state)
{
    xgraph_builder       builder;
    std::vector<node_id> inputs;
    std::vector<node_id> sinks;
    inputs.reserve(64);
    sinks.reserve(64);
    for (int i = 0; i < 64; ++i)
    {
        inputs.push_back(builder.add_input("src" + std::to_string(i)));
        sinks.push_back(builder.add_node("sink" + std::to_string(i),
            [](const std::vector<std::any>& in) -> std::any
            { return std::any_cast<int>(in[0]) + 1; }));
        builder.depends_on(sinks.back(), inputs.back());
    }
    std::shared_ptr<xgraph_dependency_graph> g;
    if (!builder.build(g).ok())
    {
        state.SkipWithError("failed to build graph");
        return;
    }

    xgraph_executor executor(xgraph_executor_options{4});
    xgraph_session  session(g, executor);
    for (const node_id input : inputs)
    {
        session.set_input(input, 1);
    }
    if (!session.evaluate(sinks).ok())
    {
        state.SkipWithError("first evaluate failed");
        return;
    }

    for (auto _ : state)
    {
        session.set_input(inputs[0], 2);
        if (!session.evaluate(sinks).ok())
        {
            state.SkipWithError("evaluate failed");
            break;
        }
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations());
    state.counters["nodes_total"]      = 128.0;
    state.counters["nodes_recomputed"] = 1.0;
}
BENCHMARK(BM_Graph_Session_OneChangedInput);

// A small portfolio: one changed quote rebuilds one curve and the instruments
// that read it. Other curves and their instruments stay cached.
static void BM_Graph_Portfolio_OneChangedQuote(benchmark::State& state)
{
    constexpr int curves      = 4;
    constexpr int instruments = 8;

    xgraph_builder       builder;
    std::vector<node_id> quotes;
    std::vector<node_id> curve_ids;
    std::vector<node_id> sinks;
    quotes.reserve(curves);
    curve_ids.reserve(curves);
    sinks.reserve(static_cast<std::size_t>(curves) * static_cast<std::size_t>(instruments));

    for (int c = 0; c < curves; ++c)
    {
        quotes.push_back(builder.add_input("quote" + std::to_string(c)));
        curve_ids.push_back(builder.add_node("curve" + std::to_string(c),
            [](const std::vector<std::any>& in) -> std::any
            { return std::any_cast<int>(in[0]) + 1; }));
        builder.depends_on(curve_ids.back(), quotes.back());
        for (int i = 0; i < instruments; ++i)
        {
            sinks.push_back(builder.add_node("px" + std::to_string(c) + "_" + std::to_string(i),
                [](const std::vector<std::any>& in) -> std::any
                { return std::any_cast<int>(in[0]) + 1; }));
            builder.depends_on(sinks.back(), curve_ids.back());
        }
    }

    std::shared_ptr<xgraph_dependency_graph> g;
    if (!builder.build(g).ok())
    {
        state.SkipWithError("failed to build graph");
        return;
    }

    xgraph_executor executor(xgraph_executor_options{4});
    xgraph_session  session(g, executor);
    for (const node_id quote : quotes)
    {
        session.set_input(quote, 1);
    }
    if (!session.evaluate(sinks).ok())
    {
        state.SkipWithError("first evaluate failed");
        return;
    }

    for (auto _ : state)
    {
        session.set_input(quotes[0], 2);
        if (!session.evaluate(sinks).ok())
        {
            state.SkipWithError("evaluate failed");
            break;
        }
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations());
    state.counters["nodes_total"]      = static_cast<double>(curves + curves * instruments);
    state.counters["nodes_recomputed"] = static_cast<double>(1 + instruments);
}
BENCHMARK(BM_Graph_Portfolio_OneChangedQuote);

}  // namespace xgraph
