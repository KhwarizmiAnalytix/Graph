// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

// Optional QuantLib consumer. Built only when QuantLib is found.
// QuantLib objects are lazy and often hold evaluation-date state, so each
// node copies the inputs it needs and prices on the calling thread of that
// node. Do not share a mutable QuantLib instrument across concurrent nodes.

#include <any>
#include <exception>
#include <iostream>
#include <memory>

#include <ql/quantlib.hpp>

#include "xgraph_builder.h"
#include "xgraph_session.h"

int main()
{
    try
    {
        using namespace QuantLib;

        xgraph::xgraph_builder builder;
        const auto             spot_id  = builder.add_input("spot");
        const auto             price_id = builder.add_node("black_scholes",
            [](const xgraph::node_inputs& inputs) -> std::any
            {
                const double spot = inputs.get<double>(0);
                const Date   today(27, December, 2026);
                Settings::instance().evaluationDate()  = today;
                const DayCounter           day_counter = Actual365Fixed();
                const auto                 calendar    = TARGET();
                Handle<Quote>              spot_quote(std::make_shared<SimpleQuote>(spot));
                Handle<YieldTermStructure> rate(
                    std::make_shared<FlatForward>(today, 0.01, day_counter));
                Handle<BlackVolTermStructure> vol(
                    std::make_shared<BlackConstantVol>(today, calendar, 0.20, day_counter));
                const auto process  = std::make_shared<BlackScholesProcess>(spot_quote, rate, vol);
                const auto payoff   = std::make_shared<PlainVanillaPayoff>(Option::Call, 100.0);
                const auto exercise = std::make_shared<EuropeanExercise>(today + Period(1, Years));
                VanillaOption option(payoff, exercise);
                option.setPricingEngine(std::make_shared<AnalyticEuropeanEngine>(process));
                return option.NPV();
            });
        builder.depends_on(price_id, spot_id);

        std::shared_ptr<xgraph::xgraph_dependency_graph> graph;
        if (!builder.build(graph).ok())
        {
            return 1;
        }

        xgraph::xgraph_executor executor(xgraph::xgraph_executor_options{1});
        xgraph::xgraph_session  session(graph, executor);
        session.set_input(spot_id, 100.0);
        if (!session.evaluate({price_id}).ok())
        {
            return 1;
        }
        std::cout << std::any_cast<double>(*session.result(price_id)) << '\n';
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
