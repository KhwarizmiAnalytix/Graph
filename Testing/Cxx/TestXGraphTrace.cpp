// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

#include <any>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "XGraphTest.h"
#include "xgraph_builder.h"
#include "xgraph_call.h"
#include "xgraph_executor.h"
#include "xgraph_session.h"
#include "xgraph_trace.h"

using namespace xgraph;

namespace
{

std::shared_ptr<xgraph_dependency_graph> wall_graph(
    node_id& width, node_id& height, node_id& rate, node_id& cost)
{
    xgraph_builder builder;
    width  = builder.add_input("width");
    height = builder.add_input("height");
    rate   = builder.add_input("rate");
    const node_id area =
        builder.add_node("area", call([](const double& w, const double& h) { return w * h; }));
    cost = builder.add_node(
        "cost", call([](const double& surface, const double& r) { return surface * r; }));
    builder.depends_on(area, width).depends_on(area, height);
    builder.depends_on(cost, area).depends_on(cost, rate);
    std::shared_ptr<xgraph_dependency_graph> graph;
    EXPECT_TRUE(builder.build(graph).ok());
    return graph;
}

std::string print_double(node_id, const std::any& value)
{
    if (value.type() != typeid(double))
    {
        return {};
    }
    return std::to_string(std::any_cast<double>(value));
}

}  // namespace

TEST(XGraphTrace, graph_dump_keeps_dependency_order_and_inputs)
{
    node_id    width = 0, height = 0, rate = 0, cost = 0;
    const auto graph = wall_graph(width, height, rate, cost);

    xgraph_trace trace;
    trace.capture_graph(*graph);
    const std::string json = trace.to_json(false);

    EXPECT_NE(json.find("\"format\":\"xgraph-trace\""), std::string::npos);
    EXPECT_NE(json.find("\"name\":\"width\""), std::string::npos);
    EXPECT_NE(json.find("\"kind\":\"input\""), std::string::npos);
    EXPECT_NE(json.find("\"name\":\"cost\""), std::string::npos);
    EXPECT_EQ(graph->dependency_range(cost)[0], 3U);
    EXPECT_EQ(graph->dependency_range(cost)[1], rate);
    EXPECT_NE(json.find("\"dependencies\":[3," + std::to_string(rate) + "]"), std::string::npos);
}

TEST(XGraphTrace, records_start_and_success_and_session_values)
{
    node_id    width = 0, height = 0, rate = 0, cost = 0;
    const auto graph = wall_graph(width, height, rate, cost);

    xgraph_trace            trace;
    xgraph_executor_options options;
    options.number_of_threads = 1;
    options.on_node_event     = trace.recorder();
    xgraph_executor executor(options);
    xgraph_session  session(graph, executor);
    ASSERT_TRUE(session.set_input(width, 4.0));
    ASSERT_TRUE(session.set_input(height, 2.5));
    ASSERT_TRUE(session.set_input(rate, 12.0));

    trace.capture_graph(*graph);
    trace.begin_run(7, {cost});
    const xgraph_execution_status status = session.evaluate({cost}, {.run_id = 7});
    trace.end_run(status);
    trace.capture_session(session, print_double);

    ASSERT_TRUE(status.ok());
    const std::string json = trace.to_json(false);
    EXPECT_NE(json.find("\"status\":\"ok\""), std::string::npos);
    EXPECT_NE(json.find("\"state\":\"started\""), std::string::npos);
    EXPECT_NE(json.find("\"state\":\"succeeded\""), std::string::npos);
    EXPECT_NE(json.find("\"has_value\":true"), std::string::npos);
    EXPECT_NE(json.find("120"), std::string::npos);
}

TEST(XGraphTrace, records_failure_and_skipped_dependents)
{
    xgraph_builder builder;
    const node_id  source = builder.add_input("source");
    const node_id  bad    = builder.add_node(
        "bad", [](const node_inputs&) -> std::any { throw std::runtime_error("boom"); });
    const node_id skipped = builder.add_node("skipped", call([](const double&) { return 1.0; }));
    builder.depends_on(bad, source).depends_on(skipped, bad);
    std::shared_ptr<xgraph_dependency_graph> graph;
    ASSERT_TRUE(builder.build(graph).ok());

    xgraph_trace            trace;
    xgraph_executor_options options;
    options.number_of_threads = 1;
    options.on_node_event     = trace.recorder();
    xgraph_executor executor(options);
    xgraph_session  session(graph, executor);
    ASSERT_TRUE(session.set_input(source, 1.0));

    trace.capture_graph(*graph);
    trace.begin_run(1, {skipped});
    const xgraph_execution_status status = session.evaluate({skipped}, {.run_id = 1});
    trace.end_run(status);
    trace.capture_session(session, print_double);

    ASSERT_FALSE(status.ok());
    const std::string json = trace.to_json(false);
    EXPECT_NE(json.find("\"status\":\"node_failed\""), std::string::npos);
    EXPECT_NE(json.find("\"state\":\"failed\""), std::string::npos);
    EXPECT_NE(json.find("\"state\":\"skipped\""), std::string::npos);
    EXPECT_NE(json.find("boom"), std::string::npos);
    EXPECT_NE(json.find("\"version\":2"), std::string::npos);
    EXPECT_NE(trace.to_chrome_trace(false).find("\"ph\":\"X\""), std::string::npos);
}
