// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include <any>
#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "XGraphTest.h"
#include "xgraph_builder.h"
#include "xgraph_dependency_graph.h"
#include "xgraph_executor.h"
#include "xgraph_passes.h"
#include "xgraph_session.h"
#include "xgraph_types.h"

using namespace xgraph;

namespace
{

// Builds a graph with a live branch (source -> mid -> sink) and a dead
// branch (dead_source -> dead_mid) that no requested sink depends on.
// Returns the graph and the node ids by role.
struct branch_graph
{
    std::shared_ptr<xgraph_dependency_graph> g;
    node_id                                  source;
    node_id                                  mid;
    node_id                                  sink;
    node_id                                  dead_source;
    node_id                                  dead_mid;
    std::atomic<int>*                        dead_ran;  // owned by caller
};

branch_graph build_branch_graph(std::atomic<int>& dead_ran)
{
    branch_graph out;
    out.dead_ran = &dead_ran;

    xgraph_builder builder;
    out.source =
        builder.add_node("source", [](const std::vector<std::any>&) -> std::any { return 2; });
    out.mid         = builder.add_node("mid",
        [](const std::vector<std::any>& in) -> std::any { return std::any_cast<int>(in[0]) * 10; });
    out.sink        = builder.add_node("sink",
        [](const std::vector<std::any>& in) -> std::any { return std::any_cast<int>(in[0]) + 1; });
    out.dead_source = builder.add_node("dead_source",
        [&dead_ran](const std::vector<std::any>&) -> std::any
        {
            ++dead_ran;
            return 99;
        });
    out.dead_mid    = builder.add_node("dead_mid",
        [&dead_ran](const std::vector<std::any>& in) -> std::any
        {
            ++dead_ran;
            return std::any_cast<int>(in[0]);
        });

    builder.depends_on(out.mid, out.source)
        .depends_on(out.sink, out.mid)
        .depends_on(out.dead_mid, out.dead_source);

    if (!builder.build(out.g).ok())
    {
        out.g = nullptr;
    }
    return out;
}

}  // namespace

// ancestor_set marks the sink and its transitive dependencies, and nothing
// from the dead branch.
TEST(XGraphPasses, ancestor_set_marks_only_live_branch)
{
    std::atomic<int>   dead_ran{0};
    const branch_graph bg = build_branch_graph(dead_ran);
    ASSERT_NE(bg.g, nullptr);

    const std::vector<char> keep = xgraph_passes::ancestor_set(*bg.g, {bg.sink});

    ASSERT_EQ(keep.size(), bg.g->node_count());
    EXPECT_TRUE(keep[bg.sink]);
    EXPECT_TRUE(keep[bg.mid]);
    EXPECT_TRUE(keep[bg.source]);
    EXPECT_FALSE(keep[bg.dead_source]);
    EXPECT_FALSE(keep[bg.dead_mid]);
}

// Only what the targets need runs.
TEST(XGraphPasses, evaluation_skips_the_dead_branch)
{
    std::atomic<int>   dead_ran{0};
    const branch_graph bg = build_branch_graph(dead_ran);
    ASSERT_NE(bg.g, nullptr);

    xgraph_executor executor;
    xgraph_session  session(bg.g, executor);
    ASSERT_TRUE(session.evaluate({bg.sink}).ok());
    EXPECT_EQ(dead_ran.load(), 0);
    EXPECT_EQ(std::any_cast<int>(*session.result(bg.sink)), 21);
    EXPECT_EQ(session.result(bg.dead_mid), nullptr);

    // Now the other branch is requested too, so it runs.
    ASSERT_TRUE(session.evaluate({bg.sink, bg.dead_mid}).ok());
    EXPECT_EQ(dead_ran.load(), 2);
    EXPECT_EQ(std::any_cast<int>(*session.result(bg.dead_mid)), 99);
}

// Liveness under fan-out: with keep_only_targets, an intermediate with two
// consumers is freed only after both have read it, and a target that also has
// a consumer is kept.
TEST(XGraphPasses, intermediates_are_released_after_their_last_consumer)
{
    auto control = std::make_shared<int>(0);

    xgraph_builder builder;
    const node_id  source = builder.add_node(
        "source", [control](const std::vector<std::any>&) -> std::any { return control; });
    const node_id left =
        builder.add_node("left", [](const std::vector<std::any>&) -> std::any { return 1; });
    const node_id right =
        builder.add_node("right", [](const std::vector<std::any>&) -> std::any { return 2; });
    const node_id top =
        builder.add_node("top", [](const std::vector<std::any>&) -> std::any { return 3; });
    builder.depends_on(left, source).depends_on(right, source).depends_on(top, left);

    std::shared_ptr<xgraph_dependency_graph> g;
    ASSERT_TRUE(builder.build(g).ok());

    const long baseline = control.use_count();

    xgraph_executor         executor(xgraph_executor_options{4});
    xgraph_session          session(g, executor);
    xgraph_evaluate_options options;
    options.keep_only_targets = true;
    ASSERT_TRUE(session.evaluate({left, right, top}, options).ok());

    EXPECT_EQ(control.use_count(), baseline);
    EXPECT_EQ(session.result(source), nullptr);
    EXPECT_EQ(std::any_cast<int>(*session.result(left)), 1);
    EXPECT_EQ(std::any_cast<int>(*session.result(right)), 2);
    EXPECT_EQ(std::any_cast<int>(*session.result(top)), 3);
}
