// SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

// Standalone linear-algebra example: no finance types, only XGraph sessions.

#include <exception>
#include <iostream>
#include <memory>
#include <vector>

#include "xgraph_builder.h"
#include "xgraph_call.h"
#include "xgraph_session.h"

using matrix = std::vector<std::vector<double>>;

matrix multiply(const matrix& left, const matrix& right)
{
    matrix out(left.size(), std::vector<double>(right.front().size(), 0.0));
    for (std::size_t i = 0; i < left.size(); ++i)
    {
        for (std::size_t k = 0; k < right.size(); ++k)
        {
            for (std::size_t j = 0; j < right.front().size(); ++j)
            {
                out[i][j] += left[i][k] * right[k][j];
            }
        }
    }
    return out;
}

double frobenius(const matrix& value)
{
    double sum = 0.0;
    for (const auto& row : value)
    {
        for (const double entry : row)
        {
            sum += entry * entry;
        }
    }
    return sum;
}

int main()
{
    try
    {
        xgraph::xgraph_builder builder;
        const auto             left    = builder.add_input("left");
        const auto             right   = builder.add_input("right");
        const auto             product = builder.add_node("product", xgraph::call(multiply));
        const auto             norm    = builder.add_node("norm", xgraph::call(frobenius));
        builder.depends_on(product, left).depends_on(product, right);
        builder.depends_on(norm, product);

        std::shared_ptr<xgraph::xgraph_dependency_graph> graph;
        if (!builder.build(graph).ok())
        {
            return 1;
        }

        xgraph::xgraph_executor executor;
        xgraph::xgraph_session  session(graph, executor);
        session.set_input(left, matrix{{1.0, 2.0}, {3.0, 4.0}});
        session.set_input(right, matrix{{5.0, 6.0}, {7.0, 8.0}});
        if (!session.evaluate({norm}).ok())
        {
            return 1;
        }
        std::cout << std::any_cast<double>(*session.result(norm)) << '\n';
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
